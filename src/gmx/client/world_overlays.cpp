#include "gmx/client/world_overlays.h"

#include "gmx/client/level_renderer.h"
#include "gmx/client/mesh_desc.h"
#include "gmx/client/world_effects_patch.h"
#include "gmx/client/world_overlays_sites.h"
#include "gmx/level/surface_patches.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace gmx::client
{
	namespace
	{
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";

		/// Vertices a dynamic mesh is given at once
		constexpr int DynamicVertices = 30000;
		/// How far over the surfaces they're drawn
		constexpr double Lift = 0.1;
		/// How far a triangle can turn from a decal's own front and still take it
		constexpr double DecalFacing = 0.3;

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		/// The material system's slots, from world_overlays_sites.h and level_renderer_sites.h
		struct Slots
		{
			bool known = false;
			// IMaterialSystem
			int findMaterial = 0;
			// IMatRenderContext
			int bind = 0;
			int getDynamicMesh = 0;
			// IMaterial
			int mappingWidth = 0;
			int mappingHeight = 0;
			int inMaterialPage = 0;
			int materialOffset = 0;
			int materialScale = 0;
			int findVar = 0;
			int materialAddRef = 0;
			int materialRelease = 0;
			// IMaterialVar
			int varFloat = 0;
		};

		/// Read once, not known when one isn't
		const Slots& KnownSlots()
		{
			static const Slots slots = [] {
				Slots read;
				read.known = true;
				auto take = [&](int& out, const Value<int>& value) {
					if (auto got = value.Get())
						out = *got;
					else
						read.known = false;
				};
				take(read.findMaterial, sites::FindMaterialSlot);
				take(read.bind, sites::BindSlot);
				take(read.getDynamicMesh, sites::GetDynamicMeshSlot);
				take(read.mappingWidth, sites::MappingWidthSlot);
				take(read.mappingHeight, sites::MappingHeightSlot);
				take(read.inMaterialPage, sites::InMaterialPageSlot);
				take(read.materialOffset, sites::MaterialOffsetSlot);
				take(read.materialScale, sites::MaterialScaleSlot);
				take(read.findVar, sites::FindVarSlot);
				take(read.materialAddRef, sites::MaterialAddRefSlot);
				take(read.materialRelease, sites::MaterialReleaseSlot);
				take(read.varFloat, sites::VarFloatSlot);
				return read;
			}();
			return slots;
		}

		struct Vertex
		{
			math::Vector3d position;
			math::Vector3f normal;
			float texture[2] = {};
			float lightmap[2] = {};
			float lightmapOffset = 0.0f;
			std::uint32_t color = 0xffffffff;
		};

		struct Piece
		{
			int page = -1;
			std::vector<Vertex> vertices;
		};

		struct Decal
		{
			void* material = nullptr;
			void* proxy = nullptr;
			partition::Bounds bounds;
			math::Vector3f s, t;
			std::vector<Piece> pieces;
		};

		struct Shadow
		{
			std::uint64_t projections = 0;
			partition::Bounds bounds;
			std::vector<Vertex> vertices;
		};

		struct State
		{
			void* materials = nullptr;
			const level::Level* level = nullptr;
			std::uint64_t clears = 0;
			std::deque<Decal> decals;
			std::unordered_map<std::uint16_t, Shadow> shadows;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void* Materials()
		{
			auto& state = Current();
			if (!state.materials)
			{
				using CreateInterfaceFn = void* (*)(const char* name, int* code);
				auto* module = GetModuleHandleA("materialsystem.dll");
				auto create = module ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface")) : nullptr;
				state.materials = create ? create(MaterialSystemVersion, nullptr) : nullptr;
			}
			return state.materials;
		}

		void Release(Decal& decal)
		{
			if (decal.material)
				Virtual<void (*)(void*)>(decal.material, KnownSlots().materialRelease)(decal.material);
			decal.material = nullptr;
		}

		void ClearDecals(State& state)
		{
			for (auto& decal : state.decals)
				Release(decal);
			state.decals.clear();
		}

		/// $decalscale, 1 without it
		double DecalScale(const Slots& slots, void* material)
		{
			bool found = false;
			auto* var = Virtual<void* (*)(void*, const char*, bool*, bool)>(material, slots.findVar)(material, "$decalscale", &found, false);
			if (!var || !found)
				return 1.0;
			double scale = Virtual<float (*)(void*)>(var, slots.varFloat)(var);
			return scale > 0.0 ? scale : 1.0;
		}

		/// Which way a decal's texture runs on a surface: s as asked, else level across a wall and along x on a floor
		void DecalAxes(const math::Vector3d& normal, const std::optional<math::Vector3d>& asked, math::Vector3d& s, math::Vector3d& t)
		{
			if (asked)
				s = *asked - normal * math::Dot(normal, *asked);
			if (!asked || math::LengthSqr(s) < 1e-6)
				s = std::abs(normal.z) < 0.7 ? math::Cross(math::Vector3d{0.0, 0.0, 1.0}, normal) : math::Vector3d{1.0, 0.0, 0.0} - normal * normal.x;
			s = math::Normalized(s);
			t = math::Cross(normal, s);
		}

		void AddDecal(State& state, const level::Level& level, const level::LightLayout& light, const WorldDecal& shot)
		{
			const auto& slots = KnownSlots();
			void* material = shot.material;
			if (!material)
			{
				auto* materials = Materials();
				if (!materials)
					return;
				material = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(materials, slots.findMaterial)(materials,
					shot.name.c_str(), "Decal textures", true, nullptr);
			}
			if (!material)
				return;
			double scale = DecalScale(slots, material);
			float offset[2] = {0.0f, 0.0f}, part[2] = {1.0f, 1.0f};
			if (Virtual<bool (*)(void*)>(material, slots.inMaterialPage)(material))
			{
				Virtual<void (*)(void*, float*)>(material, slots.materialOffset)(material, offset);
				Virtual<void (*)(void*, float*)>(material, slots.materialScale)(material, part);
			}
			double width = std::max(1, Virtual<int (*)(void*)>(material, slots.mappingWidth)(material)) * part[0] * scale;
			double height = std::max(1, Virtual<int (*)(void*)>(material, slots.mappingHeight)(material)) * part[1] * scale;
			double reach = std::max(width, height) * 0.5;
			auto normal = level::NearestSurfaceNormal(level, shot.position, reach + 8.0);
			if (!normal)
				return;
			math::Vector3d s, t;
			DecalAxes(*normal, shot.sAxis, s, t);
			// half as deep as it's wide, both ways off the surface
			double depth = std::min(width, height) * 0.5 + 4.0;
			auto plane = [&](const math::Vector3d& axis, double half) {
				return level::ClipPlane{axis, half - math::Dot(axis, shot.position)};
			};
			std::array planes{plane(s, width * 0.5), plane(-s, width * 0.5), plane(t, height * 0.5), plane(-t, height * 0.5),
				plane(*normal, depth), plane(-*normal, depth)};
			math::Vector3d extent{reach + depth, reach + depth, reach + depth};
			auto patches = level::ClipSurfaces(level, light, {shot.position - extent, shot.position + extent}, planes, *normal, DecalFacing);
			if (patches.empty())
				return;

			Decal decal;
			decal.material = material;
			decal.proxy = shot.proxy;
			decal.s = s.ToFloat();
			decal.t = t.ToFloat();
			decal.bounds = {shot.position - extent, shot.position + extent};
			for (const auto& patch : patches)
			{
				Piece piece;
				piece.page = patch.page;
				for (std::size_t v = 0; v < patch.vertices.size(); ++v)
				{
					const auto& in = patch.vertices[v];
					const auto& front = patch.normals[v / 3];
					Vertex out;
					out.position = in.position + math::Vector3d(front) * Lift;
					out.normal = front;
					auto d = in.position - shot.position;
					out.texture[0] = static_cast<float>(offset[0] + (0.5 + math::Dot(d, s) / width) * part[0]);
					out.texture[1] = static_cast<float>(offset[1] + (0.5 - math::Dot(d, t) / height) * part[1]);
					out.lightmap[0] = in.lightmap[0];
					out.lightmap[1] = in.lightmap[1];
					out.lightmapOffset = in.lightmapOffset;
					out.color = shot.color;
					piece.vertices.push_back(out);
				}
				decal.pieces.push_back(std::move(piece));
			}
			Virtual<void (*)(void*)>(material, slots.materialAddRef)(material);
			state.decals.push_back(std::move(decal));
			while (state.decals.size() > DecalLimit)
			{
				Release(state.decals.front());
				state.decals.pop_front();
			}
		}

		/// A shadow's triangles, from where the engine has it now
		void MakeShadow(Shadow& shadow, const level::Level& level, const level::LightLayout& light, const ShadowInfo& info,
			const math::Vector3d& frame)
		{
			shadow.vertices.clear();
			// rows of the world to shadow matrix, with the frame it was projected in taken out of their translation
			auto row = [&](int r) {
				math::Vector3d axis{info.worldToShadow[r][0], info.worldToShadow[r][1], info.worldToShadow[r][2]};
				return std::pair{axis, static_cast<double>(info.worldToShadow[r][3]) - math::Dot(axis, frame)};
			};
			auto [xAxis, x0] = row(0);
			auto [yAxis, y0] = row(1);
			auto [zAxis, z0] = row(2);
			double maxDist = info.maxDist;
			std::array planes{level::ClipPlane{xAxis, x0}, level::ClipPlane{-xAxis, 1.0 - x0}, level::ClipPlane{yAxis, y0},
				level::ClipPlane{-yAxis, 1.0 - y0}, level::ClipPlane{zAxis, z0}, level::ClipPlane{-zAxis, maxDist - z0}};
			// the volume's corners, from shadow space back to the world
			double m[3][3] = {{xAxis.x, xAxis.y, xAxis.z}, {yAxis.x, yAxis.y, yAxis.z}, {zAxis.x, zAxis.y, zAxis.z}};
			double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
				m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
			if (std::abs(det) < 1e-12)
				return;
			auto toWorld = [&](double x, double y, double z) {
				double b[3] = {x - x0, y - y0, z - z0};
				math::Vector3d out;
				for (int k = 0; k < 3; ++k)
				{
					double c[3][3];
					for (int r = 0; r < 3; ++r)
						for (int col = 0; col < 3; ++col)
							c[r][col] = col == k ? b[r] : m[r][col];
					out[k] = (c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) - c[0][1] * (c[1][0] * c[2][2] - c[1][2] * c[2][0]) +
								 c[0][2] * (c[1][0] * c[2][1] - c[1][1] * c[2][0])) /
						det;
				}
				return out;
			};
			partition::Bounds box{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
			for (int corner = 0; corner < 8; ++corner)
			{
				auto p = toWorld(corner & 1 ? 1.0 : 0.0, corner & 2 ? 1.0 : 0.0, corner & 4 ? maxDist : 0.0);
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					box.min[axis] = std::min(box.min[axis], p[axis]);
					box.max[axis] = std::max(box.max[axis], p[axis]);
				}
			}
			shadow.bounds = box;
			auto toward = -math::Normalized(zAxis);
			auto patches = level::ClipSurfaces(level, light, box, planes, toward, 0.0);
			double span = std::max(maxDist - info.falloffOffset, 1e-3);
			for (const auto& patch : patches)
			{
				for (std::size_t v = 0; v < patch.vertices.size(); ++v)
				{
					const auto& p = patch.vertices[v].position;
					Vertex out;
					out.normal = patch.normals[v / 3];
					out.position = p + math::Vector3d(out.normal) * Lift;
					double u = math::Dot(xAxis, p) + x0, w = math::Dot(yAxis, p) + y0, z = math::Dot(zAxis, p) + z0;
					out.texture[0] = static_cast<float>(info.texOrigin[0] + u * info.texSize[0]);
					out.texture[1] = static_cast<float>(info.texOrigin[1] + w * info.texSize[1]);
					double fade = std::clamp((z - info.falloffOffset) / span, 0.0, 1.0) * info.falloffAmount + info.falloffBias;
					auto alpha = static_cast<std::uint32_t>(std::clamp(fade, 0.0, 255.0));
					out.color = (alpha << 24) | 0x00ffffffu;
					shadow.vertices.push_back(out);
				}
			}
		}

		/// Triangles through the render context's dynamic mesh, with the material already bound
		void DrawTriangles(const Slots& slots, void* c, std::span<const Vertex> vertices, const math::Vector3d& frame, const math::Vector3f& s,
			const math::Vector3f& t)
		{
			std::vector<std::uint16_t> indices;
			for (std::size_t first = 0; first + 3 <= vertices.size(); first += DynamicVertices)
			{
				auto count = static_cast<int>(std::min<std::size_t>(DynamicVertices, vertices.size() - first) / 3 * 3);
				auto* mesh = Virtual<void* (*)(void*, bool, void*, void*, void*)>(c, slots.getDynamicMesh)(c, true, nullptr, nullptr, nullptr);
				if (!mesh || count <= 0)
					return;
				alignas(16) std::byte desc[mesh_desc::Size]{};
				Virtual<void (*)(void*, int, int, void*)>(mesh, mesh_desc::LockMeshSlot)(mesh, count, count, desc);
				for (int v = 0; v < count; ++v)
				{
					const auto& vertex = vertices[first + static_cast<std::size_t>(v)];
					auto position = (vertex.position - frame).ToFloat();
					if (auto* at = mesh_desc::Attribute(desc, mesh_desc::PositionSize, mesh_desc::Position, v))
						std::memcpy(at, &position, sizeof(position));
					if (auto* at = mesh_desc::Attribute(desc, mesh_desc::NormalSize, mesh_desc::Normal, v))
						std::memcpy(at, &vertex.normal, sizeof(vertex.normal));
					if (auto* at = mesh_desc::Attribute(desc, mesh_desc::ColorSize, mesh_desc::Color, v))
						std::memcpy(at, &vertex.color, sizeof(vertex.color));
					float bump[2] = {vertex.lightmapOffset, 0.0f};
					const float* coords[3] = {vertex.texture, vertex.lightmap, bump};
					for (int i = 0; i < 3; ++i)
					{
						if (auto* at = mesh_desc::TexCoordAt(desc, i, v))
							std::memcpy(at, coords[i], sizeof(float) * 2);
					}
					if (auto* at = mesh_desc::Attribute(desc, mesh_desc::TangentSSize, mesh_desc::TangentS, v))
						std::memcpy(at, &s, sizeof(s));
					if (auto* at = mesh_desc::Attribute(desc, mesh_desc::TangentTSize, mesh_desc::TangentT, v))
						std::memcpy(at, &t, sizeof(t));
				}
				indices.resize(static_cast<std::size_t>(count));
				for (int i = 0; i < count; ++i)
					indices[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(i);
				mesh_desc::WriteIndices(desc, indices.data(), count);
				Virtual<void (*)(void*, int, int, void*)>(mesh, mesh_desc::UnlockMeshSlot)(mesh, count, count, desc);
				Virtual<void (*)(void*, int, int)>(mesh, mesh_desc::DrawSlot)(mesh, -1, 0);
			}
		}

		/// Takes what was shot and projected since the last frame
		void Update(State& state, const level::Level& level, const level::LightLayout& light)
		{
			if (state.level != &level)
			{
				ClearDecals(state);
				state.shadows.clear();
				state.level = &level;
			}
			if (auto clears = WorldDecalClears(); clears != state.clears)
			{
				state.clears = clears;
				ClearDecals(state);
			}
			for (const auto& shot : TakeWorldDecals())
				AddDecal(state, level, light, shot);

			const auto& shadows = WorldShadows();
			std::erase_if(state.shadows, [&](const auto& entry) { return !shadows.contains(entry.first); });
			for (const auto& [handle, shadow] : shadows)
			{
				if (shadow.flashlight || !shadow.projections)
					continue;
				auto& made = state.shadows[handle];
				if (made.projections == shadow.projections)
					continue;
				made.projections = shadow.projections;
				if (const auto* info = ShadowInfoOf(handle))
					MakeShadow(made, level, light, *info, shadow.frame);
			}
		}
	}

	void DrawWorldOverlays(void* context, const math::Vector3d& frame, const std::function<bool(const partition::Bounds&)>& visible)
	{
		auto& state = Current();
		const auto& slots = KnownSlots();
		auto level = level::CurrentLevel();
		const auto* light = CurrentLightLayout();
		if (!slots.known || !level || !light)
		{
			ClearDecals(state);
			state.shadows.clear();
			state.level = nullptr;
			return;
		}
		Update(state, *level, *light);

		for (const auto& decal : state.decals)
		{
			if (!visible(decal.bounds))
				continue;
			for (const auto& piece : decal.pieces)
			{
				Virtual<void (*)(void*, void*, void*)>(context, slots.bind)(context, decal.material, decal.proxy);
				BindLightPage(context, decal.material, piece.page);
				DrawTriangles(slots, context, piece.vertices, frame, decal.s, decal.t);
			}
		}

		const auto& shadows = WorldShadows();
		for (const auto& [handle, made] : state.shadows)
		{
			auto found = shadows.find(handle);
			if (found == shadows.end() || !found->second.enabled || !found->second.material || made.vertices.empty() || !visible(made.bounds))
				continue;
			// the engine's own world shadows would have precached it, and a map with no BSP surfaces draws none
			Virtual<int (*)(void*)>(found->second.material, slots.mappingWidth)(found->second.material);
			Virtual<void (*)(void*, void*, void*)>(context, slots.bind)(context, found->second.material, found->second.proxy);
			DrawTriangles(slots, context, made.vertices, frame, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
		}
	}
}
