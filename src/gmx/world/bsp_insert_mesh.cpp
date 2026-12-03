#include "gmx/world/bsp_insert_mesh.h"

#include "gmx/world/displacement_grid.h"
#include "gmx/world/keyvalue_text.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <limits>
#include <numeric>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>

namespace gmx::world
{
	namespace
	{
		// stock lumps kept as bytes
		constexpr int EntitiesLump = 0;
		constexpr int TexdataLump = 2;
		constexpr int LightingLump = 8;
		constexpr int SurfedgesLump = 13;
		constexpr int VertNormalsLump = 30;
		constexpr int TexdataStringDataLump = 43;
		constexpr int TexdataStringTableLump = 44;
		constexpr int LightingHdrLump = 53;
		/// dtexdata_t: reflectivity, name string table index, width, height, view width, view height
		constexpr std::size_t TexdataSize = 32;
		constexpr std::size_t TexdataName = 12;
		constexpr std::size_t TexdataReflectivity = 0;

		constexpr std::int32_t SurfSky2d = 0x2;
		constexpr std::int32_t SurfSky = 0x4;
		constexpr std::int32_t SurfTrigger = 0x40;
		constexpr std::int32_t SurfNoDraw = 0x80;
		constexpr std::int32_t SurfHint = 0x100;
		constexpr std::int32_t SurfSkip = 0x200;
		/// vbsp's mark on water's surfaces
		constexpr std::int32_t SurfWarp = 0x8;
		constexpr std::int32_t SurfNoLight = 0x400;
		constexpr std::int32_t SurfBumpLight = 0x800;
		constexpr std::int32_t NotDrawn = SurfSky2d | SurfSky | SurfTrigger | SurfNoDraw | SurfHint | SurfSkip;
		/// NUM_BUMP_VECTS + 1
		constexpr int BumpedLightmaps = 4;
		/// dface_t styles: up to four, 255 ends them
		constexpr int MaxLightStyles = 4;
		constexpr std::uint8_t NoStyle = 255;
		/// Under the 16-bit index limit, with room for a face
		constexpr std::size_t BatchVertices = 60000;
		constexpr int MinPageSize = 128;

		template <class T>
		T At(const gmxbsp::Bytes& bytes, std::size_t offset)
		{
			T value{};
			if (offset + sizeof(T) <= bytes.size())
				std::memcpy(&value, bytes.data() + offset, sizeof(T));
			return value;
		}

		std::string TextOf(const gmxbsp::Bytes& data)
		{
			std::string text(reinterpret_cast<const char*>(data.data()), data.size());
			if (auto end = text.find('\0'); end != std::string::npos)
				text.resize(end);
			return text;
		}

		std::string MaterialOf(const gmxbsp::Map& map, std::int32_t texdata)
		{
			const auto& data = map.stock[TexdataLump].data;
			auto nameIndex = At<std::int32_t>(data, static_cast<std::size_t>(texdata) * TexdataSize + TexdataName);
			auto offset = At<std::int32_t>(map.stock[TexdataStringTableLump].data, static_cast<std::size_t>(nameIndex) * 4);
			const auto& names = map.stock[TexdataStringDataLump].data;
			if (offset < 0 || static_cast<std::size_t>(offset) >= names.size())
				return {};
			std::string name(reinterpret_cast<const char*>(names.data()) + offset);
			std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return name;
		}

		math::Vector3f Narrow(const math::Vector3d& v)
		{
			return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
		}

		/// Lightmapped_4WayBlend's vertex specular: green, blue and alpha lay its second, third and fourth textures over
		/// what's under them. blend is the share of each
		std::uint32_t SpecularOf(const std::array<std::uint8_t, 4>& blend)
		{
			double total = static_cast<double>(blend[0]) + blend[1] + blend[2] + blend[3];
			if (total <= 0.0)
				return 0;
			// from the top: each layer covers its share of what the ones above leave
			std::array<std::uint32_t, 4> over{};
			double left = 1.0;
			for (std::size_t k = 3; k >= 1; --k)
			{
				double share = blend[k] / total;
				double amount = left > 1e-9 ? std::clamp(share / left, 0.0, 1.0) : 0.0;
				over[k] = static_cast<std::uint32_t>(std::lround(amount * 255.0));
				left -= share;
			}
			return (over[3] << 24) | (over[1] << 8) | over[2];
		}

		/// ColorRGBExp32 to linear light
		math::Vector3f Sample(const gmxbsp::Bytes& lighting, std::size_t offset)
		{
			auto r = At<std::uint8_t>(lighting, offset);
			auto g = At<std::uint8_t>(lighting, offset + 1);
			auto b = At<std::uint8_t>(lighting, offset + 2);
			auto exponent = At<std::int8_t>(lighting, offset + 3);
			float scale = std::ldexp(1.0f, exponent) / 255.0f;
			return {r * scale, g * scale, b * scale};
		}

		/// Rows of blocks, filled top to bottom, a page at a time
		class PagePacker
		{
		public:
			PagePacker(int width, int height) : width_(width), height_(height) {}

			/// Page, x, y; nullopt when the block can't fit a page at all
			std::optional<std::tuple<int, int, int>> Place(int width, int height)
			{
				if (width > width_ || height > height_)
					return std::nullopt;
				if (pages_ == 0 || x_ + width > width_)
				{
					x_ = 0;
					y_ += row_;
					row_ = 0;
				}
				if (pages_ == 0 || y_ + height > height_)
				{
					++pages_;
					x_ = 0;
					y_ = 0;
					row_ = 0;
				}
				std::tuple<int, int, int> at{pages_ - 1, x_, y_};
				x_ += width;
				row_ = std::max(row_, height);
				return at;
			}

			int Pages() const { return pages_; }

		private:
			int width_;
			int height_;
			int pages_ = 0;
			int x_ = 0;
			int y_ = 0;
			int row_ = 0;
		};

		struct FaceInfo
		{
			std::size_t index;
			int width;
			int height;
			bool bumped;
			bool lit;
		};

		/// The mesh's triangles in charts, laid out but not yet placed on a page
		std::vector<MeshChart> ChartsOf(const TriangleMesh& mesh, double luxelSize)
		{
			// the way each faces most along: +x, -x, +y, -y, +z, -z
			std::vector<int> facing(mesh.triangles.size(), -1);
			for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
			{
				auto normal = TriangleNormal(mesh, mesh.triangles[t]);
				if (normal == math::Vector3d{})
					continue;
				std::size_t axis = 0;
				for (std::size_t k = 1; k < 3; ++k)
				{
					if (std::abs(normal[k]) > std::abs(normal[axis]))
						axis = k;
				}
				facing[t] = static_cast<int>(axis * 2 + (normal[axis] < 0.0 ? 1 : 0));
			}

			// joined through the corners they share
			std::vector<std::uint32_t> parent(mesh.triangles.size());
			std::iota(parent.begin(), parent.end(), 0u);
			auto root = [&](std::uint32_t t) {
				while (parent[t] != t)
					t = parent[t] = parent[parent[t]];
				return t;
			};
			std::unordered_map<std::uint64_t, std::uint32_t> firstAt;
			for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
			{
				if (facing[t] < 0)
					continue;
				for (auto corner : mesh.triangles[t].vertices)
				{
					auto key = static_cast<std::uint64_t>(corner) * 6 + static_cast<std::uint64_t>(facing[t]);
					auto [at, added] = firstAt.try_emplace(key, t);
					if (!added)
						parent[root(t)] = root(at->second);
				}
			}
			std::map<std::uint32_t, std::size_t> chartOf;
			std::vector<MeshChart> charts;
			std::vector<int> axisOf;
			for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
			{
				if (facing[t] < 0)
					continue;
				auto [at, added] = chartOf.try_emplace(root(t), charts.size());
				if (added)
				{
					charts.emplace_back();
					axisOf.push_back(facing[t] / 2);
				}
				charts[at->second].triangles.push_back(t);
			}

			for (std::size_t c = 0; c < charts.size(); ++c)
			{
				auto& chart = charts[c];
				// the two axes across the one it faces
				static constexpr std::size_t Across[3][2] = {{1, 2}, {0, 2}, {0, 1}};
				for (std::size_t k = 0; k < 2; ++k)
				{
					math::Vector3d axis{};
					axis[Across[axisOf[c]][k]] = 1.0 / luxelSize;
					chart.axes[k] = axis;
				}
				double low[2] = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
				double high[2] = {std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest()};
				for (auto t : chart.triangles)
				{
					for (auto corner : mesh.triangles[t].vertices)
					{
						for (std::size_t k = 0; k < 2; ++k)
						{
							double at = math::Dot(chart.axes[k], mesh.vertices[corner].position);
							low[k] = std::min(low[k], at);
							high[k] = std::max(high[k], at);
						}
					}
				}
				// a luxel of border each side
				double first[2] = {std::floor(low[0]) - 1.0, std::floor(low[1]) - 1.0};
				chart.offsets = {-first[0], -first[1]};
				chart.width = static_cast<int>(std::ceil(high[0]) + 1.0 - first[0]);
				chart.height = static_cast<int>(std::ceil(high[1]) + 1.0 - first[1]);
			}
			return charts;
		}

		/// Along increasing texture s at each vertex, from its triangles
		std::vector<math::Vector3d> TextureTangents(const TriangleMesh& mesh)
		{
			std::vector<math::Vector3d> tangents(mesh.vertices.size());
			for (const auto& triangle : mesh.triangles)
			{
				const auto& a = mesh.vertices[triangle.vertices[0]];
				const auto& b = mesh.vertices[triangle.vertices[1]];
				const auto& c = mesh.vertices[triangle.vertices[2]];
				auto e1 = b.position - a.position;
				auto e2 = c.position - a.position;
				double s1 = b.texture[0] - a.texture[0];
				double t1 = b.texture[1] - a.texture[1];
				double s2 = c.texture[0] - a.texture[0];
				double t2 = c.texture[1] - a.texture[1];
				double r = s1 * t2 - s2 * t1;
				if (std::abs(r) < 1e-12)
					continue;
				auto tangent = (e1 * t2 - e2 * t1) / r;
				for (auto corner : triangle.vertices)
					tangents[corner] += tangent;
			}
			return tangents;
		}
	}

	std::array<double, 2> TextureOrigins::Of(const std::string& material, const double (&first)[2])
	{
		return origins_.try_emplace(material, std::array{std::floor(first[0]), std::floor(first[1])}).first->second;
	}

	int LeafAt(const gmxbsp::Map& map, const math::Vector3d& point)
	{
		int node = map.models.empty() ? 0 : map.models[0].headnode;
		while (node >= 0 && static_cast<std::size_t>(node) < map.nodes.size())
		{
			const auto& n = map.nodes[node];
			const auto& plane = map.planes[n.planenum];
			double d = plane.normal[0] * point.x + plane.normal[1] * point.y + plane.normal[2] * point.z - plane.dist;
			node = n.children[d >= 0.0 ? 0 : 1];
		}
		return -1 - node;
	}

	int SkyboxArea(const gmxbsp::Map& map)
	{
		for (const auto& entity : ParseKeyValueBlocks(TextOf(map.stock[EntitiesLump].data)))
		{
			if (entity.Get("classname") != "sky_camera")
				continue;
			auto origin = NumbersIn(entity.Get("origin").value_or(""));
			if (origin.size() != 3)
				continue;
			auto leaf = LeafAt(map, {origin[0], origin[1], origin[2]});
			if (leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size())
				return map.leafs[leaf].area;
		}
		return -1;
	}

	std::expected<BspInsertMesh, std::string> BuildBspInsertMesh(const gmxbsp::Map& map, const BspInsertMeshOptions& options)
	{
		if (map.models.empty())
			return std::unexpected("the map has no world model");
		bool hdr = options.hdr && !map.facesHdr.empty() && !map.stock[LightingHdrLump].data.empty();
		const auto& faces = hdr ? map.facesHdr : map.faces;
		const auto& lighting = map.stock[hdr ? LightingHdrLump : LightingLump].data;
		const auto& surfedges = map.stock[SurfedgesLump].data;
		const auto& vertNormals = map.stock[VertNormalsLump].data;

		// each face's clusters, and whether any leaf outside the 3D skybox holds it
		auto skybox = SkyboxArea(map);
		std::vector<std::set<std::int32_t>> clusters(faces.size());
		std::vector<bool> outsideSkybox(faces.size(), false);
		for (const auto& leaf : map.leafs)
		{
			for (std::uint32_t i = 0; i < leaf.numleaffaces; ++i)
			{
				auto face = map.leafFaces[leaf.firstleafface + i];
				if (face >= faces.size())
					continue;
				if (leaf.cluster >= 0)
					clusters[face].insert(leaf.cluster);
				if (leaf.area != skybox || skybox < 0)
					outsideSkybox[face] = true;
			}
		}

		// vertex normals are handed out a face at a time, in face order, one per vertex
		std::vector<std::size_t> firstNormal(faces.size(), 0);
		for (std::size_t i = 0, next = 0; i < faces.size(); ++i)
		{
			firstNormal[i] = next;
			next += static_cast<std::size_t>(std::max(faces[i].numedges, 0));
		}

		const auto& world = map.models[0];
		std::vector<FaceInfo> drawn;
		for (auto i = static_cast<std::size_t>(world.firstface); i < static_cast<std::size_t>(world.firstface + world.numfaces) && i < faces.size(); ++i)
		{
			const auto& face = faces[i];
			if (face.texinfo < 0 || static_cast<std::size_t>(face.texinfo) >= map.texinfo.size() || face.numedges < 3)
				continue;
			if (face.dispinfo >= 0)
			{
				if (static_cast<std::size_t>(face.dispinfo) >= map.dispInfo.size() || face.numedges != 4)
					continue;
				// leaves don't list displacements: the leaf at its middle
				math::Vector3d middle{};
				for (const auto& point : FacePoints(map, face))
					middle += point * 0.25;
				auto leaf = LeafAt(map, middle);
				if (leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size())
				{
					if (map.leafs[leaf].cluster >= 0)
						clusters[i].insert(map.leafs[leaf].cluster);
					outsideSkybox[i] = map.leafs[leaf].area != skybox || skybox < 0;
				}
			}
			const auto& info = map.texinfo[face.texinfo];
			if ((info.flags & NotDrawn) || !outsideSkybox[i])
				continue;
			bool lit = !(info.flags & SurfNoLight) && face.lightofs >= 0 && face.styles[0] != 255;
			bool bumped = lit && (info.flags & SurfBumpLight);
			int width = (face.lightmapSize[0] + 1) * (bumped ? BumpedLightmaps : 1);
			drawn.push_back({i, width, face.lightmapSize[1] + 1, bumped, lit});
		}

		// the mesh's charts packed with the faces, numbered after them
		std::vector<MeshChart> charts;
		if (options.mesh && !options.mesh->Empty())
			charts = ChartsOf(*options.mesh, options.meshLuxelSize);

		// tallest first packs rows tighter
		std::vector<FaceInfo> order = drawn;
		for (std::size_t c = 0; c < charts.size(); ++c)
			order.push_back({faces.size() + c, charts[c].width, charts[c].height, false, true});
		std::ranges::stable_sort(order, [](const FaceInfo& a, const FaceInfo& b) {
			return a.height != b.height ? a.height > b.height : a.width > b.width;
		});
		auto pack = [&](int width, int height, std::map<std::size_t, std::tuple<int, int, int>>& placed) -> std::expected<int, std::string> {
			PagePacker packer(width, height);
			placed.clear();
			for (const auto& face : order)
			{
				if (!face.lit)
					continue;
				auto at = packer.Place(face.width, face.height);
				if (!at)
					return std::unexpected(std::format("face {}'s lightmap ({}x{}) doesn't fit a {}x{} page", face.index, face.width,
						face.height, width, height));
				placed.emplace(face.index, *at);
			}
			return packer.Pages();
		};
		// the smallest page that holds them all, wider before taller; past the largest, as many of those as it takes
		int pageWidth = MinPageSize;
		int pageHeight = MinPageSize;
		std::map<std::size_t, std::tuple<int, int, int>> placed;
		auto pages = pack(pageWidth, pageHeight, placed);
		while ((!pages || *pages > 1) && (pageWidth < options.maxPageSize || pageHeight < options.maxPageSize))
		{
			if (pageWidth <= pageHeight && pageWidth < options.maxPageSize)
				pageWidth *= 2;
			else
				pageHeight *= 2;
			pages = pack(pageWidth, pageHeight, placed);
		}
		if (!pages)
			return std::unexpected(pages.error());

		BspInsertMesh mesh;
		mesh.pages.resize(static_cast<std::size_t>(*pages));
		for (auto& page : mesh.pages)
		{
			page.width = pageWidth;
			page.height = pageHeight;
			page.texels.assign(static_cast<std::size_t>(pageWidth) * pageHeight, {});
		}

		// batches by material, page, and the face's first cluster
		std::map<std::tuple<std::string, int, std::int32_t>, std::vector<std::size_t>> open;
		auto batchFor = [&](const std::string& material, const math::Vector3f& reflectivity, int page, bool bumped,
							std::int32_t cluster) -> BspInsertBatch& {
			auto& list = open[{material, page, cluster}];
			if (list.empty() || mesh.batches[list.back()].vertices.size() > BatchVertices)
			{
				list.push_back(mesh.batches.size());
				auto& batch = mesh.batches.emplace_back();
				batch.material = material;
				batch.page = page;
				batch.bumped = bumped;
				batch.reflectivity = reflectivity;
				constexpr double Unset = 1e300;
				batch.bounds = {{Unset, Unset, Unset}, {-Unset, -Unset, -Unset}};
			}
			return mesh.batches[list.back()];
		};

		for (const auto& info : drawn)
		{
			const auto& face = faces[info.index];
			const auto& texinfo = map.texinfo[face.texinfo];
			auto material = MaterialOf(map, texinfo.texdata);
			int page = -1;
			int offsetX = 0;
			int offsetY = 0;
			if (auto found = placed.find(info.index); found != placed.end())
				std::tie(page, offsetX, offsetY) = found->second;

			// its lightmaps: one, or four side by side when bumped. Its light styles added up, switchable lights on as
			// they start in game
			if (page >= 0)
			{
				auto& texels = mesh.pages[static_cast<std::size_t>(page)].texels;
				int w = face.lightmapSize[0] + 1;
				int h = face.lightmapSize[1] + 1;
				int maps = info.bumped ? BumpedLightmaps : 1;
				if (info.bumped)
					mesh.pages[static_cast<std::size_t>(page)].bumped.push_back({offsetX, offsetY, w, h});
				mesh.lightmaps.push_back({info.index, page, offsetX, offsetY, w, h, info.bumped});
				for (int style = 0; style < MaxLightStyles && face.styles[style] != NoStyle; ++style)
					for (int m = 0; m < maps; ++m)
						for (int y = 0; y < h; ++y)
							for (int x = 0; x < w; ++x)
							{
								auto sample = static_cast<std::size_t>(face.lightofs) + 4 * static_cast<std::size_t>(((style * maps + m) * h + y) * w + x);
								auto& texel = texels[static_cast<std::size_t>(offsetY + y) * pageWidth + offsetX + m * w + x];
								auto light = Sample(lighting, sample);
								texel = {texel.x + light.x, texel.y + light.y, texel.z + light.z};
							}
			}

			auto first = clusters[info.index].empty() || !options.splitClusters ? -1 : *clusters[info.index].begin();
			const auto& texdata = map.stock[TexdataLump].data;
			auto at = static_cast<std::size_t>(texinfo.texdata) * TexdataSize + TexdataReflectivity;
			math::Vector3f reflectivity{At<float>(texdata, at), At<float>(texdata, at + 4), At<float>(texdata, at + 8)};
			auto& batch = batchFor(material, reflectivity, page, info.bumped, first);
			batch.water = (texinfo.flags & SurfWarp) != 0;
			for (auto cluster : clusters[info.index])
			{
				if (!std::ranges::binary_search(batch.clusters, cluster))
					batch.clusters.insert(std::ranges::upper_bound(batch.clusters, cluster), cluster);
			}

			const auto& plane = map.planes[face.planenum];
			math::Vector3f planeNormal{static_cast<float>(plane.normal[0]), static_cast<float>(plane.normal[1]), static_cast<float>(plane.normal[2])};
			if (face.side)
				planeNormal = {-planeNormal.x, -planeNormal.y, -planeNormal.z};
			// TangentSpaceSurfaceSetup: the texture's axes, and whether it's mapped backwards
			auto sAxis = math::Normalized({texinfo.textureVecs[0][0], texinfo.textureVecs[0][1], texinfo.textureVecs[0][2]});
			auto tAxis = math::Normalized({texinfo.textureVecs[1][0], texinfo.textureVecs[1][1], texinfo.textureVecs[1][2]});
			bool backwards = math::Dot(math::Vector3d(planeNormal), math::Cross(sAxis, tAxis)) > 0.0;
			auto start = static_cast<std::uint16_t>(batch.vertices.size());
			auto basis = [&](BspInsertVertex& vertex) {
				// TangentSpaceComputeBasis
				math::Vector3d normal(vertex.normal);
				auto tangentS = math::Normalized(math::Cross(normal, tAxis));
				auto tangentT = math::Normalized(math::Cross(tangentS, normal));
				vertex.tangentS = Narrow(backwards ? -tangentS : tangentS);
				vertex.tangentT = Narrow(tangentT);
			};
			auto grow = [&](const math::Vector3d& p) {
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					batch.bounds.min[axis] = std::min(batch.bounds.min[axis], p[axis]);
					batch.bounds.max[axis] = std::max(batch.bounds.max[axis], p[axis]);
				}
			};

			if (face.dispinfo >= 0)
			{
				// texture coordinates from the flat grid, the lightmap stretched over the whole grid (CalcLuxelCoords,
				// CalcDispSurfCoords)
				auto grid = DisplacementOf(map, face);
				if (!grid)
					continue;
				int size = grid->size;
				double step = 1.0 / (size - 1);
				for (int i = 0; i < size; ++i)
				{
					for (int j = 0; j < size; ++j)
					{
						auto n = static_cast<std::size_t>(i * size + j);
						const auto& flat = grid->flat[n];
						BspInsertVertex vertex;
						vertex.position = Narrow(grid->positions[n]);
						vertex.normal = Narrow(math::Normalized(DisplacementNormal(*grid, i, j)));
						basis(vertex);
						for (int axis = 0; axis < 2; ++axis)
						{
							const auto* t = texinfo.textureVecs[axis];
							vertex.base[axis] = static_cast<float>(flat.x * t[0] + flat.y * t[1] + flat.z * t[2] + t[3]);
						}
						if (page >= 0)
						{
							double luxel[2] = {0.5 + face.lightmapSize[0] * j * step, 0.5 + face.lightmapSize[1] * i * step};
							vertex.lightmap[0] = static_cast<float>((offsetX + luxel[0]) / pageWidth);
							vertex.lightmap[1] = static_cast<float>((offsetY + luxel[1]) / pageHeight);
							vertex.bumpOffset = static_cast<float>(face.lightmapSize[0] + 1) / static_cast<float>(pageWidth);
						}
						else
						{
							vertex.lightmap[0] = 0.5f;
							vertex.lightmap[1] = 0.5f;
						}
						auto alpha = std::clamp(std::lround(grid->alphas[n]), 0l, 255l);
						vertex.color = (static_cast<std::uint32_t>(alpha) << 24) | 0xffffffu;
						grow(grid->positions[n]);
						batch.vertices.push_back(vertex);
					}
				}
				for (auto index : DisplacementTriangles(size))
					batch.indices.push_back(static_cast<std::uint16_t>(start + index));
				++mesh.faces;
				continue;
			}

			for (int e = 0; e < face.numedges; ++e)
			{
				auto edge = At<std::int32_t>(surfedges, static_cast<std::size_t>(face.firstedge + e) * 4);
				const auto& edgeRecord = map.edges[static_cast<std::size_t>(std::abs(edge))];
				const auto& p = map.vertexes[static_cast<std::size_t>(edge >= 0 ? edgeRecord.v[0] : edgeRecord.v[1])].point;

				BspInsertVertex vertex;
				vertex.position = {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
				vertex.normal = planeNormal;
				auto normalIndex = firstNormal[info.index] + static_cast<std::size_t>(e);
				if (normalIndex < map.vertNormalIndices.size())
				{
					auto n = map.vertNormalIndices[normalIndex];
					if ((n + 1) * 12 <= vertNormals.size())
						vertex.normal = {At<float>(vertNormals, n * 12), At<float>(vertNormals, n * 12 + 4), At<float>(vertNormals, n * 12 + 8)};
				}
				basis(vertex);
				for (int axis = 0; axis < 2; ++axis)
				{
					const auto* t = texinfo.textureVecs[axis];
					vertex.base[axis] = static_cast<float>(p[0] * t[0] + p[1] * t[1] + p[2] * t[2] + t[3]);
				}
				if (page >= 0)
				{
					// SurfComputeLightmapCoordinate: the luxel, then its offset into the page
					for (int axis = 0; axis < 2; ++axis)
					{
						const auto* l = texinfo.lightmapVecs[axis];
						double luxel = p[0] * l[0] + p[1] * l[1] + p[2] * l[2] + l[3] - static_cast<double>(face.lightmapMins[axis]) + 0.5;
						vertex.lightmap[axis] = static_cast<float>(((axis == 0 ? offsetX : offsetY) + luxel) / (axis == 0 ? pageWidth : pageHeight));
					}
					vertex.bumpOffset = static_cast<float>(face.lightmapSize[0] + 1) / static_cast<float>(pageWidth);
				}
				else
				{
					vertex.lightmap[0] = 0.5f;
					vertex.lightmap[1] = 0.5f;
				}
				grow({p[0], p[1], p[2]});
				batch.vertices.push_back(vertex);
			}
			// a convex polygon: a fan
			for (int e = 2; e < face.numedges; ++e)
			{
				batch.indices.push_back(start);
				batch.indices.push_back(static_cast<std::uint16_t>(start + e - 1));
				batch.indices.push_back(static_cast<std::uint16_t>(start + e));
			}
			++mesh.faces;
		}

		if (!charts.empty())
		{
			const auto& triangles = *options.mesh;
			auto normals = VertexNormals(triangles);
			std::vector<std::vector<int>> openEdges(triangles.triangles.size());
			if (options.meshSkirt > 0.0)
			{
				for (auto [t, k] : BorderEdges(triangles, options.meshSkirtGrid))
					openEdges[t].push_back(k);
			}
			auto tangents = TextureTangents(triangles);
			// materials as the map's texdata has them
			std::map<std::string, math::Vector3f> reflectivities;
			const auto& texdata = map.stock[TexdataLump].data;
			for (std::size_t i = 0; (i + 1) * TexdataSize <= texdata.size(); ++i)
			{
				auto at = i * TexdataSize + TexdataReflectivity;
				reflectivities.try_emplace(MaterialOf(map, static_cast<std::int32_t>(i)),
					math::Vector3f{At<float>(texdata, at), At<float>(texdata, at + 4), At<float>(texdata, at + 8)});
			}
			std::vector<std::string> materials;
			for (auto name : triangles.materials)
			{
				std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				materials.push_back(std::move(name));
			}
			// until it's lit: the light from above in the map's first leaf ambient sample, or full. Ambient cubes don't
			// have a luxel's 1/255
			math::Vector3f start{1.0f, 1.0f, 1.0f};
			if (!map.leafAmbientLighting.empty())
			{
				const auto* up = map.leafAmbientLighting.front().cube + 4 * 4;
				float scale = std::ldexp(1.0f, static_cast<std::int8_t>(up[3]));
				start = {up[0] * scale, up[1] * scale, up[2] * scale};
			}

			for (std::size_t c = 0; c < charts.size(); ++c)
			{
				auto& chart = charts[c];
				auto found = placed.find(faces.size() + c);
				if (found == placed.end())
					continue;
				std::tie(chart.page, chart.x, chart.y) = found->second;
				auto& page = mesh.pages[static_cast<std::size_t>(chart.page)];
				for (int y = 0; y < chart.height; ++y)
					for (int x = 0; x < chart.width; ++x)
						page.texels[static_cast<std::size_t>(chart.y + y) * static_cast<std::size_t>(pageWidth) + static_cast<std::size_t>(chart.x + x)] = start;

				std::map<std::pair<std::size_t, std::uint32_t>, std::uint16_t> made;
				for (auto t : chart.triangles)
				{
					const auto& triangle = triangles.triangles[t];
					const auto& material = materials[triangle.material];
					auto reflectivity = reflectivities.contains(material) ? reflectivities[material] : math::Vector3f{0.25f, 0.25f, 0.25f};
					auto& batch = batchFor(material, reflectivity, chart.page, false, -1);
					auto batchIndex = static_cast<std::size_t>(&batch - mesh.batches.data());
					for (auto corner : triangle.vertices)
					{
						auto [at, added] = made.try_emplace({batchIndex, corner}, static_cast<std::uint16_t>(batch.vertices.size()));
						if (added)
						{
							const auto& source = triangles.vertices[corner];
							const auto& p = source.position;
							BspInsertVertex vertex;
							vertex.position = Narrow(p);
							auto normal = normals[corner];
							vertex.normal = Narrow(normal);
							auto tangent = tangents[corner] - normal * math::Dot(tangents[corner], normal);
							if (math::Length(tangent) < 1e-9)
								tangent = math::Cross(normal, std::abs(normal.z) < 0.9 ? math::Vector3d{0.0, 0.0, 1.0} : math::Vector3d{1.0, 0.0, 0.0});
							auto tangentS = math::Normalized(tangent);
							vertex.tangentS = Narrow(tangentS);
							vertex.tangentT = Narrow(math::Normalized(math::Cross(normal, tangentS)));
							std::array<double, 2> drawnFrom{};
							if (options.textureOrigins)
								drawnFrom = options.textureOrigins->Of(triangles.materials[triangle.material], source.texture);
							vertex.base[0] = static_cast<float>(source.texture[0] - drawnFrom[0]);
							vertex.base[1] = static_cast<float>(source.texture[1] - drawnFrom[1]);
							vertex.lightmap[0] = static_cast<float>((chart.x + math::Dot(chart.axes[0], p) + chart.offsets[0]) / pageWidth);
							vertex.lightmap[1] = static_cast<float>((chart.y + math::Dot(chart.axes[1], p) + chart.offsets[1]) / pageHeight);
							vertex.specular = SpecularOf(source.blend);
							for (std::size_t axis = 0; axis < 3; ++axis)
							{
								batch.bounds.min[axis] = std::min(batch.bounds.min[axis], p[axis]);
								batch.bounds.max[axis] = std::max(batch.bounds.max[axis], p[axis]);
							}
							batch.vertices.push_back(vertex);
						}
						batch.indices.push_back(at->second);
					}
					for (auto k : openEdges[t])
					{
						// the edge's two vertices and the two below them, both ways round
						auto top = static_cast<std::uint16_t>(made.at({batchIndex, triangle.vertices[static_cast<std::size_t>(k)]}));
						auto next = static_cast<std::uint16_t>(made.at({batchIndex, triangle.vertices[static_cast<std::size_t>((k + 1) % 3)]}));
						auto below = static_cast<std::uint16_t>(batch.vertices.size());
						for (auto from : {top, next})
						{
							auto vertex = batch.vertices[from];
							vertex.position.z -= static_cast<float>(options.meshSkirt);
							batch.bounds.min.z = std::min(batch.bounds.min.z, static_cast<double>(vertex.position.z));
							batch.vertices.push_back(vertex);
						}
						auto nextBelow = static_cast<std::uint16_t>(below + 1);
						for (auto index : {top, next, nextBelow, top, nextBelow, below, top, nextBelow, next, top, below, nextBelow})
							batch.indices.push_back(index);
					}
				}
				mesh.charts.push_back(std::move(chart));
			}
		}
		return mesh;
	}

	std::vector<BspInsertWater> WaterOf(const gmxbsp::Map& map)
	{
		std::vector<BspInsertWater> water(map.leafWaterData.size());
		std::vector<bool> filled(water.size(), false);
		for (const auto& leaf : map.leafs)
		{
			if (leaf.leafWaterDataID < 0 || static_cast<std::size_t>(leaf.leafWaterDataID) >= water.size())
				continue;
			auto& bounds = water[static_cast<std::size_t>(leaf.leafWaterDataID)].bounds;
			partition::Bounds box{{leaf.mins[0], leaf.mins[1], leaf.mins[2]}, {leaf.maxs[0], leaf.maxs[1], leaf.maxs[2]}};
			if (!filled[static_cast<std::size_t>(leaf.leafWaterDataID)])
				bounds = box;
			for (std::size_t k = 0; k < 3; ++k)
			{
				bounds.min[k] = std::min(bounds.min[k], box.min[k]);
				bounds.max[k] = std::max(bounds.max[k], box.max[k]);
			}
			filled[static_cast<std::size_t>(leaf.leafWaterDataID)] = true;
		}
		std::vector<BspInsertWater> out;
		for (std::size_t i = 0; i < water.size(); ++i)
		{
			if (!filled[i])
				continue;
			const auto& data = map.leafWaterData[i];
			auto& w = water[i];
			w.surfaceZ = data.surfaceZ;
			w.minZ = data.minZ;
			if (data.surfaceTexInfoID >= 0 && static_cast<std::size_t>(data.surfaceTexInfoID) < map.texinfo.size())
				w.material = MaterialOf(map, map.texinfo[static_cast<std::size_t>(data.surfaceTexInfoID)].texdata);
			out.push_back(std::move(w));
		}
		return out;
	}

	BspInsertMesh FarMeshOf(const BspInsertMesh& mesh, const std::vector<bool>& drawn, const std::string& material)
	{
		BspInsertMesh far;
		far.faces = mesh.faces;
		auto gamma = [](float linear) {
			auto value = std::pow(std::clamp(linear, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f;
			return static_cast<std::uint32_t>(std::clamp(std::lround(value), 0l, 255l));
		};
		auto lightAt = [&](const BspInsertBatch& batch, const BspInsertVertex& vertex) -> math::Vector3f {
			if (batch.page < 0 || static_cast<std::size_t>(batch.page) >= mesh.pages.size())
				return {1.0f, 1.0f, 1.0f};
			const auto& page = mesh.pages[static_cast<std::size_t>(batch.page)];
			auto x = std::clamp(static_cast<int>(vertex.lightmap[0] * static_cast<float>(page.width)), 0, page.width - 1);
			auto y = std::clamp(static_cast<int>(vertex.lightmap[1] * static_cast<float>(page.height)), 0, page.height - 1);
			return page.texels[static_cast<std::size_t>(y) * static_cast<std::size_t>(page.width) + static_cast<std::size_t>(x)];
		};

		for (std::size_t b = 0; b < mesh.batches.size(); ++b)
		{
			if (b >= drawn.size() || !drawn[b])
				continue;
			const auto& batch = mesh.batches[b];
			if (far.batches.empty() || far.batches.back().vertices.size() + batch.vertices.size() > BatchVertices)
			{
				auto& next = far.batches.emplace_back();
				next.material = material;
				constexpr double Unset = 1e300;
				next.bounds = {{Unset, Unset, Unset}, {-Unset, -Unset, -Unset}};
			}
			auto& out = far.batches.back();
			auto start = static_cast<std::uint16_t>(out.vertices.size());
			for (const auto& vertex : batch.vertices)
			{
				auto light = lightAt(batch, vertex);
				auto colour = vertex;
				colour.color = 0xff000000u | (gamma(batch.reflectivity.x * light.x) << 16) | (gamma(batch.reflectivity.y * light.y) << 8) |
					gamma(batch.reflectivity.z * light.z);
				out.vertices.push_back(colour);
			}
			for (auto index : batch.indices)
				out.indices.push_back(static_cast<std::uint16_t>(start + index));
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				out.bounds.min[axis] = std::min(out.bounds.min[axis], batch.bounds.min[axis]);
				out.bounds.max[axis] = std::max(out.bounds.max[axis], batch.bounds.max[axis]);
			}
		}
		return far;
	}
}
