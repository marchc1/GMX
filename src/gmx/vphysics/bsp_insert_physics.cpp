#include "gmx/vphysics/bsp_insert_physics.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/bsp_insert_collision.h"
#include "gmx/log.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/vphysics/vphysics_patch.h"
#include "gmx/world/displacement_grid.h"
#include "gmx/world/bsp_insert_generators.h"
#include "gmx/world/bsp_insert_mesh.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <string_view>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// vcollide_t: solid count (15 bits), solids, key values
		constexpr std::ptrdiff_t CollideSolids = 0x8;
		constexpr std::ptrdiff_t CollideKeyValues = 0x10;
		// IVPhysicsKeyParser
		constexpr int BlockNameSlot = 1;
		constexpr int FinishedSlot = 2;
		constexpr int ParseSolidSlot = 3;
		constexpr int ParseFluidSlot = 4;
		constexpr int ParseSurfaceTableSlot = 6;
		constexpr int SkipBlockSlot = 9;
		/// solid_t starts with its index; the rest is room for its names, mass centre and objectparams_t
		constexpr std::size_t SolidSize = 0x1000;
		/// fluid_t: index, surfaceprop[512], then fluidparams_t (surface plane, current velocity, ...) 8-byte aligned
		constexpr std::size_t FluidSize = 0x400;
		constexpr std::ptrdiff_t FluidSurfaceProp = 4;
		constexpr std::ptrdiff_t FluidPlane = 0x208;
		constexpr std::ptrdiff_t FluidCurrent = 0x218;
		// IPhysicsEnvironment
		constexpr int IsCollisionModelUsedSlot = 55;
		using IsCollisionModelUsedFn = bool (*)(void* environment, void* collide);
		// IPhysicsCollision
		constexpr int ConvexFromPlanesSlot = 2;
		constexpr int SetConvexGameDataSlot = 5;
		constexpr int PolysoupCreateSlot = 10;
		constexpr int PolysoupDestroySlot = 11;
		constexpr int PolysoupAddTriangleSlot = 12;
		constexpr int ConvertPolysoupToCollideSlot = 13;
		constexpr int ConvertConvexToCollideSlot = 14;
		constexpr int CreateQueryModelSlot = 42;
		constexpr int DestroyQueryModelSlot = 43;
		// ICollisionQuery
		constexpr int ConvexCountSlot = 1;
		constexpr int TriangleCountSlot = 2;
		constexpr int ConvexGameDataSlot = 3;
		constexpr int TriangleVertsSlot = 4;
		constexpr int TriangleMaterialSlot = 6;
		constexpr int SetTriangleMaterialSlot = 7;
		/// VPHYSICS_MERGE: vbsp merges hull points closer than this
		constexpr float HullMerge = 0.01f;
		// IPhysicsSurfaceProps
		constexpr int SurfacePropCountSlot = 2;
		constexpr int GetPropNameSlot = 7;
		constexpr int SetWorldMaterialIndexTableSlot = 8;
		/// A triangle's material is 7 bits, 0 being its object's own
		constexpr std::size_t MaterialSlotCount = 128;
		using MaterialTable = std::array<int, MaterialSlotCount>;
		/// Well under the 24-bit size of a polysoup's compact surface (152 bytes a triangle)
		constexpr std::size_t SoupTriangles = 40000;
		/// vphysics drops a triangle smaller than 7.75e-4 square inches with a warning
		constexpr double SmallestTriangle = 1e-3;
		/// CONTENTS_SOLID, for a displacement without contents
		constexpr unsigned SolidContents = 0x1;
		constexpr unsigned WaterContents = 0x20;

		using KeyParserCreateFn = void* (*)(void* collision, const char* keyValues);
		using KeyParserDestroyFn = void (*)(void* collision, void* parser);
		using BlockNameFn = const char* (*)(void* parser);
		using FinishedFn = bool (*)(void* parser);
		using ParseFn = void (*)(void* parser, void* block, void* handler);
		using SkipBlockFn = void (*)(void* parser);
		using GetCallbackFlagsFn = unsigned short (*)(void* object);
		using SetCallbackFlagsFn = void (*)(void* object, unsigned short flags);
		using SetContentsFn = void (*)(void* object, unsigned int contents);
		using CreateFluidControllerFn = void* (*)(void* environment, void* object, void* params);
		using DestroyFluidControllerFn = void (*)(void* environment, void* controller);

		/// IVPhysicsKeyHandler: what the parser hands keys it doesn't know. A solid's contents is one
		class SolidKeys
		{
		public:
			virtual void ParseKeyValue(void*, const char* key, const char* value)
			{
				if (std::string_view(key) == "contents")
					contents = static_cast<unsigned int>(std::strtoul(value, nullptr, 10));
			}

			virtual void SetDefaults(void*) { contents = 0; }

			unsigned int contents = 0;
		};

		/// Triangles of one surface and contents, from displacements or a mesh
		struct TriangleSolid
		{
			void* collide = nullptr;
			int surfaceProp = 0;
			unsigned contents = 0;
		};

		/// A BSP-insert map's world solids rebuilt from its brushes, by solid index, and its displacements, shared by its
		/// placements
		class Hulls
		{
		public:
			explicit Hulls(void* collision) : collision_(collision) {}
			~Hulls()
			{
				for (auto& [index, collide] : solids)
					Virtual<void (*)(void*, void*)>(collision_, DestroyCollideSlot)(collision_, collide);
				for (auto& displacement : displacements)
					Virtual<void (*)(void*, void*)>(collision_, DestroyCollideSlot)(collision_, displacement.collide);
				for (auto& mesh : meshes)
					Virtual<void (*)(void*, void*)>(collision_, DestroyCollideSlot)(collision_, mesh.collide);
			}
			Hulls(const Hulls&) = delete;
			Hulls& operator=(const Hulls&) = delete;

			std::map<int, void*> solids;
			std::vector<TriangleSolid> displacements;
			std::vector<TriangleSolid> meshes;

		private:
			void* collision_;
		};

		struct CachedHulls
		{
			std::weak_ptr<const engine::BspInsertCollision> bspInsert;
			std::shared_ptr<Hulls> hulls;
		};

		struct Bodies
		{
			/// Keeps the BSP-insert's collision, which the objects are made from
			std::shared_ptr<const world::CollisionPiece> piece;
			std::shared_ptr<Hulls> hulls;
			std::vector<void*> objects;
			std::vector<void*> fluids;
			/// What the objects were made from
			std::vector<void*> collides;
		};

		/// vphysics' one table from a triangle's material number to a surface (CIVPMaterialManager's prop map), which
		/// PhysCreateWorld_Shared fills from the main map's "materialtable" (client.dll 0x1802af67f in 2026.09.17): what
		/// the map uses, the rest 0. The map's numbers stay; each BSP-insert surface takes a free one
		struct MaterialSlots
		{
			MaterialTable surfaces{};
			std::array<bool, MaterialSlotCount> taken{};
			bool warned = false;
		};

		struct State
		{
			void* environment = nullptr;
			void* worldEntity = nullptr;
			std::optional<MaterialSlots> slots;
			std::map<const world::CollisionPiece*, Bodies> bodies;
			/// Kept as long as the BSP-insert's collision is, so a map that comes back into range doesn't rebuild them
			std::map<const engine::BspInsertCollision*, CachedHulls> hulls;
			/// Destroyed, but kept until the environment's dead objects no longer use their collides
			std::vector<Bodies> retired;
			/// The chunks every BSP-insert has its bodies for
			std::shared_ptr<const world::ChunkSnapshot> made;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		/// A triangle's outward normal, from its points clockwise
		math::Vector3d TriangleNormal(const float* points)
		{
			math::Vector3d a{points[0], points[1], points[2]};
			math::Vector3d b{points[3], points[4], points[5]};
			math::Vector3d c{points[6], points[7], points[8]};
			return math::Normalized(math::Cross(c - a, b - a));
		}

		/// Each triangle of the rebuilt solid takes the material of the shipped solid's triangle from the same brush that
		/// faces most the same way, renumbered by remap. Gives how many rebuilt hulls have no brush in the shipped solid
		int CopyMaterials(void* collision, void* shipped, void* rebuilt, const std::function<int(int)>& remap)
		{
			int unmatched = 0;
			auto* from = Virtual<void* (*)(void*, void*)>(collision, CreateQueryModelSlot)(collision, shipped);
			auto* to = Virtual<void* (*)(void*, void*)>(collision, CreateQueryModelSlot)(collision, rebuilt);
			if (from && to)
			{
				auto convexCount = [](void* query) { return Virtual<int (*)(void*)>(query, ConvexCountSlot)(query); };
				auto triangleCount = [](void* query, int convex) {
					return Virtual<int (*)(void*, int)>(query, TriangleCountSlot)(query, convex);
				};
				auto brushOf = [](void* query, int convex) {
					return Virtual<unsigned (*)(void*, int)>(query, ConvexGameDataSlot)(query, convex);
				};
				auto normalOf = [](void* query, int convex, int triangle) {
					float points[9];
					Virtual<void (*)(void*, int, int, float*)>(query, TriangleVertsSlot)(query, convex, triangle, points);
					return TriangleNormal(points);
				};
				std::map<unsigned, int> shippedConvex;
				for (int i = 0, count = convexCount(from); i < count; ++i)
					shippedConvex.emplace(brushOf(from, i), i);
				for (int i = 0, count = convexCount(to); i < count; ++i)
				{
					auto found = shippedConvex.find(brushOf(to, i));
					if (found == shippedConvex.end())
					{
						++unmatched;
						continue;
					}
					auto source = found->second;
					auto sourceTriangles = triangleCount(from, source);
					for (int t = 0, triangles = triangleCount(to, i); t < triangles; ++t)
					{
						auto normal = normalOf(to, i, t);
						int best = -1;
						double bestDot = -2.0;
						for (int u = 0; u < sourceTriangles; ++u)
						{
							auto dot = math::Dot(normal, normalOf(from, source, u));
							if (dot > bestDot)
							{
								bestDot = dot;
								best = u;
							}
						}
						if (best < 0)
							continue;
						auto material = Virtual<int (*)(void*, int, int)>(from, TriangleMaterialSlot)(from, source, best);
						Virtual<void (*)(void*, int, int, int)>(to, SetTriangleMaterialSlot)(to, i, t, remap(material));
					}
				}
			}
			if (from)
				Virtual<void (*)(void*, void*)>(collision, DestroyQueryModelSlot)(collision, from);
			if (to)
				Virtual<void (*)(void*, void*)>(collision, DestroyQueryModelSlot)(collision, to);
			return unmatched;
		}

		/// ConvertWorldBrushesToPhysCollide: a hull per brush with the contents, from its planes, the brush's index as its
		/// game data. Sky and 3D skybox brushes are empty in the BSP-insert's collision, so they're left out
		void* BuildSolid(void* collision, const engine::BspInsertCollision& bspInsert, int contents, void* shipped,
			const std::function<int(int)>& remap, int& hullCount, int& unmatched)
		{
			std::vector<void*> convexes;
			for (auto& brush : bspInsert.WorldBrushes(contents))
			{
				auto* convex = Virtual<void* (*)(void*, float*, int, float)>(collision, ConvexFromPlanesSlot)(collision,
					brush.planes.data(), static_cast<int>(brush.planes.size() / 4), HullMerge);
				if (!convex)
					continue;
				Virtual<void (*)(void*, void*, unsigned)>(collision, SetConvexGameDataSlot)(collision, convex,
					static_cast<unsigned>(brush.index));
				convexes.push_back(convex);
			}
			hullCount = static_cast<int>(convexes.size());
			if (convexes.empty())
				return nullptr;
			// it frees the convexes
			auto* collide = Virtual<void* (*)(void*, void**, int)>(collision, ConvertConvexToCollideSlot)(collision, convexes.data(),
				static_cast<int>(convexes.size()));
			if (collide && shipped)
				unmatched += CopyMaterials(collision, shipped, collide, remap);
			return collide;
		}

		/// Triangle soups of a few thousand triangles each, three corners a triangle, by surface and contents
		std::vector<TriangleSolid> Soups(void* collision, const std::map<std::tuple<int, unsigned>, std::vector<math::Vector3d>>& groups,
			int& triangleCount)
		{
			std::vector<TriangleSolid> solids;
			for (const auto& [key, points] : groups)
			{
				auto [prop, contents] = key;
				for (std::size_t first = 0; first < points.size(); first += SoupTriangles * 3)
				{
					auto* soup = Virtual<void* (*)(void*)>(collision, PolysoupCreateSlot)(collision);
					if (!soup)
						continue;
					auto last = std::min(points.size(), first + SoupTriangles * 3);
					for (auto t = first; t + 2 < last; t += 3)
					{
						Vector3f corners[3];
						for (std::size_t k = 0; k < 3; ++k)
						{
							const auto& p = points[t + k];
							corners[k] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
						}
						// material 0: the object's own
						Virtual<void (*)(void*, void*, const Vector3f&, const Vector3f&, const Vector3f&, int)>(collision,
							PolysoupAddTriangleSlot)(collision, soup, corners[0], corners[1], corners[2], 0);
					}
					auto* collide = Virtual<void* (*)(void*, void*, bool)>(collision, ConvertPolysoupToCollideSlot)(collision, soup, false);
					Virtual<void (*)(void*, void*)>(collision, PolysoupDestroySlot)(collision, soup);
					if (!collide)
						continue;
					solids.push_back({collide, prop, contents});
					triangleCount += static_cast<int>((last - first) / 3);
				}
			}
			return solids;
		}

		/// The map's displacements as triangle soups, with the triangles CM_CreateDispPhysCollide gives each, grouped by
		/// surface and contents. Those of the 3D skybox and those flagged without physics are left out
		std::vector<TriangleSolid> BuildDisplacements(void* collision, void* surfaceProps, const engine::BspInsertCollision& bspInsert,
			int& triangleCount)
		{
			triangleCount = 0;
			gmxbsp::Map map;
			std::string error;
			if (!gmxbsp::Load(bspInsert.File().string().c_str(), map, &error, {.skipUnwidened = true}))
			{
				Log::Warning("insert {}: no displacement physics: {}", bspInsert.Map(), error);
				return {};
			}
			if (map.dispInfo.empty() || map.models.empty())
				return {};

			auto skybox = world::SkyboxArea(map);
			auto propCount = Virtual<int (*)(void*)>(surfaceProps, SurfacePropCountSlot)(surfaceProps);
			std::map<std::tuple<int, unsigned>, std::vector<math::Vector3d>> groups;
			const auto& model = map.models[0];
			for (auto i = model.firstface; i < model.firstface + model.numfaces && static_cast<std::size_t>(i) < map.faces.size(); ++i)
			{
				const auto& face = map.faces[static_cast<std::size_t>(i)];
				auto grid = world::DisplacementOf(map, face);
				if (!grid || (grid->flags & world::DisplacementNoPhysics))
					continue;
				math::Vector3d middle{};
				for (const auto& point : world::FacePoints(map, face))
					middle += point * 0.25;
				auto leaf = world::LeafAt(map, middle);
				if (skybox >= 0 && leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size() && map.leafs[leaf].area == skybox)
					continue;
				int prop = -1;
				if (face.texinfo >= 0 && static_cast<std::size_t>(face.texinfo) < map.texinfo.size())
					prop = bspInsert.SurfaceProp(map.texinfo[static_cast<std::size_t>(face.texinfo)].texdata);
				if (prop < 0 || prop >= propCount)
					prop = 0;
				auto contents = static_cast<unsigned>(map.dispInfo[static_cast<std::size_t>(face.dispinfo)].contents);
				auto& points = groups[{prop, contents ? contents : SolidContents}];
				auto indices = world::DisplacementTriangles(grid->size);
				for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
				{
					const auto& a = grid->positions[static_cast<std::size_t>(indices[t])];
					const auto& b = grid->positions[static_cast<std::size_t>(indices[t + 1])];
					const auto& c = grid->positions[static_cast<std::size_t>(indices[t + 2])];
					if (math::Length(math::Cross(b - a, c - a)) * 0.5 < SmallestTriangle)
						continue;
					points.insert(points.end(), {a, b, c});
				}
			}

			auto solids = Soups(collision, groups, triangleCount);
			for (const auto& solid : solids)
				Log::Info("insert {}: displacements with surface {}, contents {:#x}", bspInsert.Map(),
					Virtual<const char* (*)(void*, int)>(surfaceProps, GetPropNameSlot)(surfaceProps, solid.surfaceProp), solid.contents);
			return solids;
		}

		/// The map's mesh as triangle soups, by surface
		std::vector<TriangleSolid> BuildMesh(void* collision, void* surfaceProps, const engine::BspInsertCollision& bspInsert,
			int& triangleCount)
		{
			triangleCount = 0;
			const auto* mesh = bspInsert.Mesh();
			if (!mesh)
				return {};
			auto propCount = Virtual<int (*)(void*)>(surfaceProps, SurfacePropCountSlot)(surfaceProps);
			std::map<std::tuple<int, unsigned>, std::vector<math::Vector3d>> groups;
			for (const auto& triangle : mesh->triangles)
			{
				const auto& a = mesh->vertices[triangle.vertices[0]].position;
				const auto& b = mesh->vertices[triangle.vertices[1]].position;
				const auto& c = mesh->vertices[triangle.vertices[2]].position;
				if (math::Length(math::Cross(b - a, c - a)) * 0.5 < SmallestTriangle)
					continue;
				int prop = bspInsert.MeshSurfaceProp(triangle.material);
				if (prop < 0 || prop >= propCount)
					prop = 0;
				auto& points = groups[{prop, SolidContents}];
				points.insert(points.end(), {a, b, c});
			}
			return Soups(collision, groups, triangleCount);
		}

		void Destroy(void* environment, Bodies& bodies)
		{
			for (auto* fluid : bodies.fluids)
				Virtual<DestroyFluidControllerFn>(environment, DestroyFluidControllerSlot)(environment, fluid);
			for (auto* object : bodies.objects)
				Virtual<DestroyObjectFn>(environment, DestroyObjectSlot)(environment, object);
			bodies.fluids.clear();
			bodies.objects.clear();
		}

		struct SolidBlock
		{
			int index = 0;
			unsigned contents = 0;
		};

		struct FluidBlock
		{
			alignas(16) std::byte data[FluidSize]{};
		};

		/// The world's solids, fluids and material numbers (-1 where it has none) from its vcollide's key values
		void ParseBlocks(void* collision, const char* keyValues, std::vector<SolidBlock>& solids, std::vector<FluidBlock>& fluids,
			MaterialTable& materials)
		{
			materials.fill(-1);
			auto* parser = Virtual<KeyParserCreateFn>(collision, KeyParserCreateSlot)(collision, keyValues);
			if (!parser)
				return;
			while (!Virtual<FinishedFn>(parser, FinishedSlot)(parser))
			{
				std::string_view block = Virtual<BlockNameFn>(parser, BlockNameSlot)(parser);
				if (block == "solid" || block == "staticsolid")
				{
					alignas(16) std::byte solid[SolidSize]{};
					SolidKeys keys;
					Virtual<ParseFn>(parser, ParseSolidSlot)(parser, solid, &keys);
					solids.push_back({Get<int>(solid, 0), keys.contents});
				}
				else if (block == "fluid")
				{
					auto& fluid = fluids.emplace_back();
					Virtual<ParseFn>(parser, ParseFluidSlot)(parser, fluid.data, nullptr);
				}
				else if (block == "materialtable")
					Virtual<void (*)(void*, int*, void*)>(parser, ParseSurfaceTableSlot)(parser, materials.data(), nullptr);
				else
					Virtual<SkipBlockFn>(parser, SkipBlockSlot)(parser);
			}
			Virtual<KeyParserDestroyFn>(collision, KeyParserDestroySlot)(collision, parser);
		}

		/// A generated map's water as vbsp would write its fluid: solid index 1, its top as the surface. Nullopt without any
		std::optional<FluidBlock> GeneratedFluid(void* collision, const engine::BspInsertCollision& bspInsert)
		{
			std::optional<float> top;
			for (const auto& brush : bspInsert.WorldBrushes(static_cast<int>(WaterContents)))
			{
				for (std::size_t p = 0; p + 3 < brush.planes.size(); p += 4)
				{
					if (brush.planes[p + 2] > 0.99f)
						top = std::max(top.value_or(brush.planes[p + 3]), brush.planes[p + 3]);
				}
			}
			if (!top)
				return std::nullopt;
			auto text = std::format("fluid\n{{\n\"index\" \"1\"\n\"surfaceprop\" \"water\"\n\"damping\" \"0.2\"\n"
				"\"surfaceplane\" \"0 0 1 {}\"\n\"currentvelocity\" \"0 0 0\"\n\"contents\" \"{}\"\n}}\n", *top, WaterContents);
			std::vector<SolidBlock> solids;
			std::vector<FluidBlock> fluids;
			MaterialTable materials;
			ParseBlocks(collision, text.c_str(), solids, fluids, materials);
			if (fluids.empty())
				return std::nullopt;
			return fluids.front();
		}

		/// The slots as the main map left them
		MaterialSlots MainMaterialSlots(void* collision)
		{
			MaterialSlots slots;
			slots.taken[0] = true;
			const auto* collide = engine::MainWorldCollide();
			const auto* keyValues = collide ? Get<const char*>(collide, CollideKeyValues) : nullptr;
			if (!keyValues)
				return slots;
			std::vector<SolidBlock> solids;
			std::vector<FluidBlock> fluids;
			MaterialTable materials;
			ParseBlocks(collision, keyValues, solids, fluids, materials);
			for (std::size_t i = 1; i < MaterialSlotCount; ++i)
			{
				slots.taken[i] = materials[i] >= 0;
				slots.surfaces[i] = std::max(materials[i], 0);
			}
			return slots;
		}

		/// The material number of a surface: one that has it already, else a free one, highest first. 0 when none is left
		int MaterialSlotOf(State& state, int surface)
		{
			auto& slots = *state.slots;
			for (std::size_t i = 1; i < MaterialSlotCount; ++i)
			{
				if (slots.taken[i] && slots.surfaces[i] == surface)
					return static_cast<int>(i);
			}
			for (auto i = MaterialSlotCount - 1; i > 0; --i)
			{
				if (slots.taken[i])
					continue;
				slots.taken[i] = true;
				slots.surfaces[i] = surface;
				auto* surfaceProps = PhysicsInterfaces().surfaceProps;
				Virtual<void (*)(void*, const int*, int)>(surfaceProps, SetWorldMaterialIndexTableSlot)(surfaceProps,
					slots.surfaces.data(), static_cast<int>(MaterialSlotCount));
				return static_cast<int>(i);
			}
			if (!slots.warned)
			{
				Log::Warning("insert physics: all {} material numbers are taken; more surfaces fall back to their object's",
					MaterialSlotCount - 1);
				slots.warned = true;
			}
			return 0;
		}

		/// The BSP-insert map's solids rebuilt without its sky and 3D skybox, once for all its placements. Their triangles'
		/// Without collision models in its map (a generated one), each hull triangle takes the surface of the brush side it
		/// lies on, from the map's brushes
		void SetSideMaterials(State& state, void* collision, void* rebuilt, const engine::BspInsertCollision& bspInsert)
		{
			gmxbsp::Map map;
			std::string error;
			if (!gmxbsp::Load(bspInsert.File().string().c_str(), map, &error, {.skipUnwidened = true}))
			{
				Log::Warning("insert {}: no surfaces for its hulls: {}", bspInsert.Map(), error);
				return;
			}
			constexpr int BrushesLump = 18;
			const auto& brushes = map.stock[BrushesLump].data;
			auto* query = Virtual<void* (*)(void*, void*)>(collision, CreateQueryModelSlot)(collision, rebuilt);
			if (!query)
				return;
			for (int convex = 0, count = Virtual<int (*)(void*)>(query, ConvexCountSlot)(query); convex < count; ++convex)
			{
				auto brush = Virtual<unsigned (*)(void*, int)>(query, ConvexGameDataSlot)(query, convex);
				if ((static_cast<std::size_t>(brush) + 1) * 12 > brushes.size())
					continue;
				std::int32_t first = 0, sides = 0;
				std::memcpy(&first, brushes.data() + brush * 12, 4);
				std::memcpy(&sides, brushes.data() + brush * 12 + 4, 4);
				for (int t = 0, triangles = Virtual<int (*)(void*, int)>(query, TriangleCountSlot)(query, convex); t < triangles; ++t)
				{
					float points[9];
					Virtual<void (*)(void*, int, int, float*)>(query, TriangleVertsSlot)(query, convex, t, points);
					auto normal = TriangleNormal(points);
					int surface = -1;
					double best = -2.0;
					for (auto side = first; side < first + sides && static_cast<std::size_t>(side) < map.brushSides.size(); ++side)
					{
						const auto& record = map.brushSides[static_cast<std::size_t>(side)];
						if (record.planenum < 0 || static_cast<std::size_t>(record.planenum) >= map.planes.size() || record.texinfo < 0 ||
							static_cast<std::size_t>(record.texinfo) >= map.texinfo.size())
							continue;
						const auto& plane = map.planes[static_cast<std::size_t>(record.planenum)];
						auto dot = math::Dot(normal, {plane.normal[0], plane.normal[1], plane.normal[2]});
						if (dot > best)
						{
							best = dot;
							surface = bspInsert.SurfaceProp(map.texinfo[static_cast<std::size_t>(record.texinfo)].texdata);
						}
					}
					if (surface >= 0)
						Virtual<void (*)(void*, int, int, int)>(query, SetTriangleMaterialSlot)(query, convex, t, MaterialSlotOf(state, surface));
				}
			}
			Virtual<void (*)(void*, void*)>(collision, DestroyQueryModelSlot)(collision, query);
		}

		/// materials are renumbered from the BSP-insert's table to the shared one. Without shipped solids (a generated map),
		/// from its brush sides
		std::shared_ptr<Hulls> HullsOf(State& state, const engine::BspInsertCollision& bspInsert, std::span<const SolidBlock> blocks,
			void* const* shipped, int solidCount, const MaterialTable& materials)
		{
			if (auto known = state.hulls.find(&bspInsert); known != state.hulls.end() && !known->second.bspInsert.expired())
				return known->second.hulls;
			auto* collision = PhysicsInterfaces().collision;
			if (!state.slots)
				state.slots = MainMaterialSlots(collision);
			auto remap = [&](int local) {
				if (local <= 0 || static_cast<std::size_t>(local) >= MaterialSlotCount || materials[static_cast<std::size_t>(local)] < 0)
					return 0;
				return MaterialSlotOf(state, materials[static_cast<std::size_t>(local)]);
			};
			auto hulls = std::make_shared<Hulls>(collision);
			auto start = std::chrono::steady_clock::now();
			int built = 0;
			int stock = 0;
			int unmatched = 0;
			for (const auto& block : blocks)
			{
				if (block.index < 0 || block.index >= solidCount)
					continue;
				int count = 0;
				auto* from = shipped ? shipped[block.index] : nullptr;
				if (auto* collide = BuildSolid(collision, bspInsert, static_cast<int>(block.contents), from, remap, count, unmatched))
				{
					if (!from)
						SetSideMaterials(state, collision, collide, bspInsert);
					hulls->solids.emplace(block.index, collide);
				}
				built += count;
				if (!from)
					continue;
				if (auto* query = Virtual<void* (*)(void*, void*)>(collision, CreateQueryModelSlot)(collision, from))
				{
					stock += Virtual<int (*)(void*)>(query, ConvexCountSlot)(query);
					Virtual<void (*)(void*, void*)>(collision, DestroyQueryModelSlot)(collision, query);
				}
			}
			int triangles = 0;
			hulls->displacements = BuildDisplacements(collision, PhysicsInterfaces().surfaceProps, bspInsert, triangles);
			int meshTriangles = 0;
			hulls->meshes = BuildMesh(collision, PhysicsInterfaces().surfaceProps, bspInsert, meshTriangles);
			auto took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			Log::Info("insert {}: {} hulls in {} solids rebuilt from its brushes, {} displacement triangles in {} solids, {} mesh"
				" triangles in {} solids, in {:.0f} ms; the map's own have {} hulls ({} of ours not in them)", bspInsert.Map(), built,
				hulls->solids.size(), triangles, hulls->displacements.size(), meshTriangles, hulls->meshes.size(), took, stock, unmatched);
			state.hulls[&bspInsert] = {bspInsert.weak_from_this(), hulls};
			return hulls;
		}

		Bodies Make(State& state, const std::shared_ptr<const world::CollisionPiece>& piece, const engine::BspInsertPiece& bspInsert)
		{
			Bodies bodies{piece, nullptr, {}, {}, {}};
			const auto& interfaces = PhysicsInterfaces();
			auto* environment = state.environment;
			std::vector<SolidBlock> solidBlocks;
			std::vector<FluidBlock> fluidBlocks;
			MaterialTable materials;
			int solidCount = 1;
			void* const* solids = nullptr;
			const auto* collide = bspInsert.Collision().WorldCollide();
			auto shipped = collide ? Get<std::uint16_t>(collide, 0) & 0x7fff : 0;
			const auto* keyValues = collide ? Get<const char*>(collide, CollideKeyValues) : nullptr;
			if (shipped > 0 && keyValues && Get<void* const*>(collide, CollideSolids))
			{
				solidCount = shipped;
				solids = Get<void* const*>(collide, CollideSolids);
				ParseBlocks(interfaces.collision, keyValues, solidBlocks, fluidBlocks, materials);
			}
			else
			{
				// a generated map has no collision models: its solid brushes are one solid, its water another, a fluid's
				solidBlocks.push_back({0, SolidContents});
				if (auto fluid = GeneratedFluid(interfaces.collision, bspInsert.Collision()))
				{
					solidBlocks.push_back({1, WaterContents});
					fluidBlocks.push_back(*fluid);
					solidCount = 2;
				}
			}
			bodies.hulls = HullsOf(state, bspInsert.Collision(), solidBlocks, solids, solidCount, materials);

			// a client's physics is in its frame, and moves with it
			auto origin = bspInsert.Origin() - engine::ClientFrame().value_or(math::Vector3d{});
			Vector3f position{static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
			Vector3f angles{0.0f, 90.0f * static_cast<float>(bspInsert.QuarterTurns()), 0.0f};
			auto surface = [&](const char* name) {
				return Virtual<GetSurfaceIndexFn>(interfaces.surfaceProps, GetSurfaceIndexSlot)(interfaces.surfaceProps, name);
			};
			int world = surface("default");

			auto make = [&](const void* solid, int material, const char* name) -> void* {
				if (!solid)
					return nullptr;
				ObjectParams params;
				params.name = name;
				params.gameData = state.worldEntity;
				auto* object = Virtual<CreatePolyObjectFn>(environment, CreatePolyObjectStaticSlot)(environment, solid, material,
					&position, &angles, &params);
				if (!object)
					return nullptr;
				auto flags = Virtual<GetCallbackFlagsFn>(object, GetCallbackFlagsSlot)(object);
				Virtual<SetCallbackFlagsFn>(object, SetCallbackFlagsSlot)(object, static_cast<unsigned short>(flags | FluidTouchCallback));
				// made through float metres: far out it goes where the double says
				if (DoublePhysicsObjects() && IsFar(origin))
					DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), origin,
						{0.0f, angles.y, 0.0f}, true);
				bodies.objects.push_back(object);
				bodies.collides.push_back(const_cast<void*>(solid));
				return object;
			};

			for (const auto& block : solidBlocks)
			{
				// a generated map's water is only its fluid's
				if (!solids && (block.contents & WaterContents))
					continue;
				auto rebuilt = bodies.hulls->solids.find(block.index);
				if (rebuilt == bodies.hulls->solids.end())
					continue;
				if (auto* object = make(rebuilt->second, world, "gmx insert"))
					Virtual<SetContentsFn>(object, SetContentsSlot)(object, block.contents);
			}
			for (const auto& displacement : bodies.hulls->displacements)
			{
				if (auto* object = make(displacement.collide, displacement.surfaceProp, "gmx insert displacement"))
					Virtual<SetContentsFn>(object, SetContentsSlot)(object, displacement.contents);
			}
			for (const auto& mesh : bodies.hulls->meshes)
			{
				if (auto* object = make(mesh.collide, mesh.surfaceProp, "gmx insert mesh"))
					Virtual<SetContentsFn>(object, SetContentsSlot)(object, mesh.contents);
			}
			for (auto& fluid : fluidBlocks)
			{
				auto index = Get<int>(fluid.data, 0);
				if (index <= 0 || (solids && index >= solidCount))
					continue;
				const void* solid = solids ? solids[index] : nullptr;
				if (!solids)
				{
					auto rebuilt = bodies.hulls->solids.find(index);
					solid = rebuilt != bodies.hulls->solids.end() ? rebuilt->second : nullptr;
				}
				auto* object = make(solid, surface(reinterpret_cast<const char*>(fluid.data + FluidSurfaceProp)), "gmx insert fluid");
				if (!object)
					continue;
				// the controller takes its plane in world space, as the object is now
				float plane[4];
				float current[3];
				std::memcpy(plane, fluid.data + FluidPlane, sizeof(plane));
				std::memcpy(current, fluid.data + FluidCurrent, sizeof(current));
				auto turns = bspInsert.QuarterTurns();
				auto normal = world::QuarterTurned({plane[0], plane[1], plane[2]}, turns);
				auto velocity = world::QuarterTurned({current[0], current[1], current[2]}, turns);
				float worldPlane[4] = {static_cast<float>(normal.x), static_cast<float>(normal.y), static_cast<float>(normal.z),
					static_cast<float>(plane[3] + math::Dot(normal, origin))};
				float worldCurrent[3] = {static_cast<float>(velocity.x), static_cast<float>(velocity.y), static_cast<float>(velocity.z)};
				std::memcpy(fluid.data + FluidPlane, worldPlane, sizeof(worldPlane));
				std::memcpy(fluid.data + FluidCurrent, worldCurrent, sizeof(worldCurrent));
				if (auto* controller = Virtual<CreateFluidControllerFn>(environment, CreateFluidControllerSlot)(environment, object,
						fluid.data + FluidPlane))
					bodies.fluids.push_back(controller);
			}
			return bodies;
		}
	}

	void UpdateBspInsertPhysics()
	{
		auto& state = Current();
		const auto& interfaces = PhysicsInterfaces();
		if (!interfaces.physics)
			return;
		auto* environment = Virtual<GetEnvironmentFn>(interfaces.physics, GetActiveEnvironmentByIndexSlot)(interfaces.physics, 0);
		if (environment != state.environment)
		{
			// a gone environment took its objects with it
			state.bodies.clear();
			state.retired.clear();
			state.hulls.clear();
			state.slots.reset();
			state.worldEntity = nullptr;
			state.made = nullptr;
			state.environment = environment;
		}
		if (!environment)
			return;

		std::erase_if(state.hulls, [](const auto& entry) { return entry.second.bspInsert.expired(); });
		// with the delete queue on (the server's), a destroyed object stays in the world until the queue is cleaned up
		std::erase_if(state.retired, [&](const Bodies& bodies) {
			return std::ranges::none_of(bodies.collides, [&](void* collide) {
				return Virtual<IsCollisionModelUsedFn>(environment, IsCollisionModelUsedSlot)(environment, collide);
			});
		});

		auto chunks = engine::LoadedChunks();
		if (chunks == state.made && state.retired.empty())
			return;
		std::map<const world::CollisionPiece*, std::shared_ptr<const world::CollisionPiece>> wanted;
		if (chunks)
		{
			for (const auto& piece : chunks->pieces)
			{
				if (dynamic_cast<const engine::BspInsertPiece*>(piece.get()))
					wanted.emplace(piece.get(), piece);
			}
		}
		for (auto it = state.bodies.begin(); it != state.bodies.end();)
		{
			if (wanted.contains(it->first))
			{
				++it;
				continue;
			}
			Destroy(environment, it->second);
			state.retired.push_back(std::move(it->second));
			it = state.bodies.erase(it);
		}
		if (wanted.size() == state.bodies.size())
		{
			state.made = chunks;
			return;
		}

		if (!state.worldEntity)
		{
			int count = 0;
			auto* const* objects = Virtual<GetObjectListFn>(environment, GetObjectListSlot)(environment, &count);
			state.worldEntity = FindWorldEntity(objects, count);
			if (!state.worldEntity)
				return;
		}
		for (const auto& [key, piece] : wanted)
		{
			if (state.bodies.contains(key))
				continue;
			const auto& bspInsert = static_cast<const engine::BspInsertPiece&>(*piece);
			auto bodies = Make(state, piece, bspInsert);
			Log::Info("insert {}: {} static objects and {} fluids at {} {} {}", bspInsert.Collision().Map(), bodies.objects.size(),
				bodies.fluids.size(), bspInsert.Origin().x, bspInsert.Origin().y, bspInsert.Origin().z);
			state.bodies.emplace(key, std::move(bodies));
		}
		state.made = chunks;
	}
}
