#include "gmx/world/studio_model.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace gmx::world
{
	namespace
	{
		// studiohdr_t
		constexpr std::size_t MdlVersion = 4;
		constexpr std::size_t MdlHullMin = 104;
		constexpr std::size_t MdlViewMin = 128;
		constexpr std::size_t MdlTextureCount = 204;
		constexpr std::size_t MdlTextureIndex = 208;
		constexpr std::size_t MdlFolderCount = 212;
		constexpr std::size_t MdlFolderIndex = 216;
		constexpr std::size_t MdlSkinRefCount = 220;
		constexpr std::size_t MdlSkinFamilyCount = 224;
		constexpr std::size_t MdlSkinIndex = 228;
		constexpr std::size_t MdlBodyPartIndex = 236;
		constexpr std::size_t MdlRootLod = 377;
		/// mstudiotexture_t, mstudiomodel_t and mstudiomesh_t as stored
		constexpr std::size_t TextureSize = 64;
		constexpr std::size_t ModelMeshCount = 72;
		constexpr std::size_t ModelMeshIndex = 76;
		constexpr std::size_t ModelVertexIndex = 84;
		constexpr std::size_t MeshSize = 116;
		constexpr std::size_t MeshVertexOffset = 12;
		/// mstudiovertex_t: bone weights, then position, normal, uv
		constexpr std::size_t StudioVertexSize = 48;

		// vertexFileHeader_t
		constexpr std::size_t VvdLodVertices = 16;
		constexpr std::size_t VvdFixupCount = 48;
		constexpr std::size_t VvdFixupIndex = 52;
		constexpr std::size_t VvdVertexIndex = 56;
		constexpr std::size_t VvdTangentIndex = 60;

		// OptimizedModel: FileHeader_t, then the packed body part, model, LOD, mesh, strip group and strip headers
		constexpr std::size_t VtxBodyPartIndex = 32;
		constexpr std::size_t VtxMeshSize = 9;
		constexpr std::size_t VtxStripSize = 27;
		constexpr std::size_t VtxVertexSize = 9;
		constexpr std::uint8_t StripTriangleList = 1;
		constexpr std::uint8_t StripTriangleStrip = 2;

		class Reader
		{
		public:
			Reader(std::span<const std::uint8_t> bytes, const char* what) : bytes_(bytes), what_(what) {}

			template <class T>
			T At(std::size_t offset) const
			{
				if (offset + sizeof(T) > bytes_.size())
				{
					ok_ = false;
					return T{};
				}
				T value;
				std::memcpy(&value, bytes_.data() + offset, sizeof(T));
				return value;
			}

			std::string String(std::size_t offset) const
			{
				if (offset >= bytes_.size())
				{
					ok_ = false;
					return {};
				}
				auto end = std::find(bytes_.begin() + static_cast<std::ptrdiff_t>(offset), bytes_.end(), std::uint8_t{0});
				return std::string(bytes_.begin() + static_cast<std::ptrdiff_t>(offset), end);
			}

			/// count, when that many records of size bytes fit in the file. More fails the read and gives 0, fewer than
			/// none gives 0
			std::int32_t Fits(std::int32_t count, std::size_t size) const
			{
				if (count <= 0)
					return 0;
				if (static_cast<std::size_t>(count) > bytes_.size() / size)
				{
					ok_ = false;
					return 0;
				}
				return count;
			}
			/// How many records of size bytes the file could hold
			std::size_t Room(std::size_t size) const { return bytes_.size() / size; }
			void Fail() const { ok_ = false; }

			bool Ok() const { return ok_; }
			const char* What() const { return what_; }

		private:
			std::span<const std::uint8_t> bytes_;
			const char* what_;
			mutable bool ok_ = true;
		};

		std::size_t Offset(std::size_t base, std::int32_t relative)
		{
			return base + static_cast<std::size_t>(static_cast<std::int64_t>(relative));
		}
	}

	int MaterialOf(const StudioModel& model, const StudioMesh& mesh, int skin)
	{
		if (model.skins.empty())
			return mesh.material;
		const auto& family = model.skins[skin >= 0 && static_cast<std::size_t>(skin) < model.skins.size() ? static_cast<std::size_t>(skin) : 0];
		if (mesh.material < 0 || static_cast<std::size_t>(mesh.material) >= family.size())
			return mesh.material;
		return family[static_cast<std::size_t>(mesh.material)];
	}

	int LodForMetric(const StudioModel& model, int lods, float metric)
	{
		auto count = static_cast<int>(model.switchPoints.size());
		if (count > 1 && model.switchPoints.back() < 0.0f)
			--count;
		lods = std::min(lods, count);
		if (lods <= 0)
			return 0;
		for (int i = std::min(model.rootLod, lods - 1); i < lods - 1; ++i)
		{
			if (model.switchPoints[static_cast<std::size_t>(i + 1)] > metric)
				return i;
		}
		return lods - 1;
	}

	std::expected<StudioModel, std::string> ParseStudioModel(std::span<const std::uint8_t> mdlBytes, std::span<const std::uint8_t> vvdBytes,
		std::span<const std::uint8_t> vtxBytes, int lod)
	{
		Reader mdl(mdlBytes, "MDL");
		Reader vvd(vvdBytes, "VVD");
		Reader vtx(vtxBytes, "VTX");
		if (mdl.At<std::uint32_t>(0) != 0x54534449 || vvd.At<std::uint32_t>(0) != 0x56534449)
			return std::unexpected("not an MDL and VVD");
		auto version = mdl.At<std::int32_t>(MdlVersion);
		StudioModel out;
		out.rootLod = mdl.At<std::uint8_t>(MdlRootLod);

		// bounds: the view box, or the hull when it's empty
		auto box = [&](std::size_t at) {
			partition::Bounds b;
			for (std::size_t k = 0; k < 3; ++k)
			{
				b.min[k] = mdl.At<float>(at + k * 4);
				b.max[k] = mdl.At<float>(at + 12 + k * 4);
			}
			return b;
		};
		out.bounds = box(MdlViewMin);
		if (out.bounds.min == out.bounds.max)
			out.bounds = box(MdlHullMin);

		// materials, and the skin family 0 table from mesh materials to them
		auto textureCount = mdl.Fits(mdl.At<std::int32_t>(MdlTextureCount), TextureSize);
		auto textureIndex = static_cast<std::size_t>(mdl.At<std::int32_t>(MdlTextureIndex));
		for (std::int32_t t = 0; t < textureCount && mdl.Ok(); ++t)
		{
			auto at = textureIndex + static_cast<std::size_t>(t) * TextureSize;
			out.materials.push_back(mdl.String(Offset(at, mdl.At<std::int32_t>(at))));
		}
		auto folderCount = mdl.Fits(mdl.At<std::int32_t>(MdlFolderCount), 4);
		auto folderIndex = static_cast<std::size_t>(mdl.At<std::int32_t>(MdlFolderIndex));
		for (std::int32_t f = 0; f < folderCount && mdl.Ok(); ++f)
		{
			auto folder = mdl.String(static_cast<std::size_t>(mdl.At<std::int32_t>(folderIndex + static_cast<std::size_t>(f) * 4)));
			std::ranges::replace(folder, '\\', '/');
			if (!folder.empty() && folder.back() != '/')
				folder += '/';
			out.materialFolders.push_back(std::move(folder));
		}
		auto skinRefs = mdl.Fits(mdl.At<std::int32_t>(MdlSkinRefCount), 2);
		auto skinFamilies = mdl.Fits(mdl.At<std::int32_t>(MdlSkinFamilyCount), 2);
		auto skinIndex = static_cast<std::size_t>(mdl.At<std::int32_t>(MdlSkinIndex));
		if (static_cast<std::size_t>(skinFamilies) * static_cast<std::size_t>(skinRefs) > mdl.Room(2))
			mdl.Fail();
		for (std::int32_t family = 0; family < skinFamilies && skinRefs > 0 && mdl.Ok(); ++family)
		{
			auto& row = out.skins.emplace_back();
			for (std::int32_t ref = 0; ref < skinRefs; ++ref)
				row.push_back(mdl.At<std::int16_t>(skinIndex + (static_cast<std::size_t>(family) * static_cast<std::size_t>(skinRefs) + ref) * 2));
		}

		// the VVD's vertices through its fixups, no more than it has room for
		std::vector<std::uint32_t> order;
		auto vertexRoom = vvd.Room(StudioVertexSize);
		auto fixupCount = vvd.Fits(vvd.At<std::int32_t>(VvdFixupCount), 12);
		auto fixupIndex = static_cast<std::size_t>(vvd.At<std::int32_t>(VvdFixupIndex));
		auto vertexIndex = static_cast<std::size_t>(vvd.At<std::int32_t>(VvdVertexIndex));
		auto tangentIndex = static_cast<std::size_t>(vvd.At<std::int32_t>(VvdTangentIndex));
		if (fixupCount == 0)
		{
			auto count = vvd.Fits(vvd.At<std::int32_t>(VvdLodVertices), StudioVertexSize);
			for (std::int32_t i = 0; i < count; ++i)
				order.push_back(static_cast<std::uint32_t>(i));
		}
		for (std::int32_t f = 0; f < fixupCount && vvd.Ok(); ++f)
		{
			auto at = fixupIndex + static_cast<std::size_t>(f) * 12;
			auto source = vvd.At<std::int32_t>(at + 4);
			auto count = vvd.Fits(vvd.At<std::int32_t>(at + 8), StudioVertexSize);
			if (order.size() + static_cast<std::size_t>(count) > vertexRoom)
			{
				vvd.Fail();
				break;
			}
			for (std::int32_t i = 0; i < count; ++i)
				order.push_back(static_cast<std::uint32_t>(std::int64_t{source} + i));
		}
		auto vertexAt = [&](std::size_t index) {
			StudioVertex v;
			v.lightIndex = static_cast<float>(index);
			if (index >= order.size())
			{
				return v;
			}
			auto at = vertexIndex + static_cast<std::size_t>(order[index]) * StudioVertexSize;
			v.position = {vvd.At<float>(at + 16), vvd.At<float>(at + 20), vvd.At<float>(at + 24)};
			v.normal = {vvd.At<float>(at + 28), vvd.At<float>(at + 32), vvd.At<float>(at + 36)};
			v.uv[0] = vvd.At<float>(at + 40);
			v.uv[1] = vvd.At<float>(at + 44);
			if (tangentIndex)
			{
				auto t = tangentIndex + static_cast<std::size_t>(order[index]) * 16;
				for (std::size_t k = 0; k < 4; ++k)
					v.tangent[k] = vvd.At<float>(t + k * 4);
			}
			return v;
		};

		// body part 0, model 0, in the MDL and the VTX
		auto bodyParts = static_cast<std::size_t>(mdl.At<std::int32_t>(MdlBodyPartIndex));
		auto model = Offset(bodyParts, mdl.At<std::int32_t>(bodyParts + 12));
		auto meshCount = mdl.At<std::int32_t>(model + ModelMeshCount);
		auto meshIndex = mdl.At<std::int32_t>(model + ModelMeshIndex);
		auto modelVertex = mdl.At<std::int32_t>(model + ModelVertexIndex) / static_cast<std::int32_t>(StudioVertexSize);

		auto vtxBody = static_cast<std::size_t>(vtx.At<std::int32_t>(VtxBodyPartIndex));
		auto vtxModel = Offset(vtxBody, vtx.At<std::int32_t>(vtxBody + 4));
		auto vtxLodCount = vtx.Fits(vtx.At<std::int32_t>(vtxModel), 12);
		auto vtxLods = Offset(vtxModel, vtx.At<std::int32_t>(vtxModel + 4));
		for (std::int32_t l = 0; l < vtxLodCount && vtx.Ok(); ++l)
			out.switchPoints.push_back(vtx.At<float>(vtxLods + static_cast<std::size_t>(l) * 12 + 8));
		if (out.switchPoints.empty())
			return std::unexpected("no levels of detail");
		lod = std::clamp(lod, 0, static_cast<int>(out.switchPoints.size()) - 1);
		auto vtxLod = vtxLods + static_cast<std::size_t>(lod) * 12;
		auto vtxMeshCount = vtx.At<std::int32_t>(vtxLod);
		auto vtxMeshes = Offset(vtxLod, vtx.At<std::int32_t>(vtxLod + 4));
		// strip groups are 25 bytes, 33 in v49 models with topology
		std::size_t groupSize = version >= 49 ? 33 : 25;
		// what the VTX could hold in all: its vertices, and its indices made into triangles
		auto vertexBudget = vtx.Room(VtxVertexSize);
		auto indexBudget = vtx.Room(2) * 3;
		std::size_t vertexTotal = 0, indexTotal = 0;

		for (std::int32_t m = 0; m < std::min(meshCount, vtxMeshCount) && mdl.Ok() && vtx.Ok(); ++m)
		{
			auto mdlMesh = Offset(model, meshIndex) + static_cast<std::size_t>(m) * MeshSize;
			auto meshVertexOffset = mdl.At<std::int32_t>(mdlMesh + MeshVertexOffset);
			StudioMesh mesh;
			mesh.material = mdl.At<std::int32_t>(mdlMesh);
			auto vtxMesh = vtxMeshes + static_cast<std::size_t>(m) * VtxMeshSize;
			auto groupCount = vtx.Fits(vtx.At<std::int32_t>(vtxMesh), groupSize);
			auto groups = Offset(vtxMesh, vtx.At<std::int32_t>(vtxMesh + 4));
			for (std::int32_t g = 0; g < groupCount && vtx.Ok(); ++g)
			{
				auto group = groups + static_cast<std::size_t>(g) * groupSize;
				auto vertexCount = vtx.Fits(vtx.At<std::int32_t>(group), VtxVertexSize);
				auto vertices = Offset(group, vtx.At<std::int32_t>(group + 4));
				auto indices = Offset(group, vtx.At<std::int32_t>(group + 12));
				auto stripCount = vtx.Fits(vtx.At<std::int32_t>(group + 16), VtxStripSize);
				auto strips = Offset(group, vtx.At<std::int32_t>(group + 20));
				vertexTotal += static_cast<std::size_t>(vertexCount);
				if (vertexTotal > vertexBudget)
				{
					vtx.Fail();
					break;
				}
				auto first = mesh.vertices.size();
				for (std::int32_t v = 0; v < vertexCount; ++v)
				{
					auto original = vtx.At<std::uint16_t>(vertices + static_cast<std::size_t>(v) * VtxVertexSize + 4);
					mesh.vertices.push_back(vertexAt(static_cast<std::size_t>(std::int64_t{modelVertex} + meshVertexOffset + original)));
				}
				auto index = [&](std::int64_t i) {
					return static_cast<std::uint16_t>(first + vtx.At<std::uint16_t>(indices + static_cast<std::size_t>(i) * 2));
				};
				for (std::int32_t s = 0; s < stripCount && vtx.Ok(); ++s)
				{
					auto strip = strips + static_cast<std::size_t>(s) * VtxStripSize;
					auto count = vtx.Fits(vtx.At<std::int32_t>(strip), 2);
					indexTotal += static_cast<std::size_t>(count) * 3;
					if (indexTotal > indexBudget)
					{
						vtx.Fail();
						break;
					}
					auto start = vtx.At<std::int32_t>(strip + 4);
					auto flags = vtx.At<std::uint8_t>(strip + 18);
					if (flags & StripTriangleList)
					{
						for (std::int32_t i = 0; i < count; ++i)
							mesh.indices.push_back(index(std::int64_t{start} + i));
					}
					else if (flags & StripTriangleStrip)
					{
						for (std::int32_t i = 2; i < count; ++i)
						{
							auto a = index(std::int64_t{start} + i - 2), b = index(std::int64_t{start} + i - 1), c = index(std::int64_t{start} + i);
							if (a == b || b == c || a == c)
								continue;
							if (i % 2 == 0)
								mesh.indices.insert(mesh.indices.end(), {a, b, c});
							else
								mesh.indices.insert(mesh.indices.end(), {b, a, c});
						}
					}
				}
			}
			if (!mesh.indices.empty())
				out.meshes.push_back(std::move(mesh));
		}
		for (const auto* reader : {&mdl, &vvd, &vtx})
		{
			if (!reader->Ok())
				return std::unexpected(std::format("the {} is shorter than it says", reader->What()));
		}
		if (out.meshes.empty())
			return std::unexpected("no meshes at that level of detail");
		return out;
	}
}
