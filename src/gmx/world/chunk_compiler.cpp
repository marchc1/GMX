#include "gmx/world/chunk_compiler.h"

#include "gmx/world/boxes.h"
#include "gmx/world/brush_faces.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <deque>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <tuple>

namespace gmx::world
{
	namespace
	{
		constexpr int EntitiesLump = 0;
		constexpr int TexdataLump = 2;
		constexpr int VisibilityLump = 4;
		constexpr int LightingLump = 8;
		constexpr int LeafsLump = 10;
		constexpr int SurfedgesLump = 13;
		constexpr int BrushesLump = 18;
		constexpr int AreasLump = 20;
		constexpr int TexdataStringDataLump = 43;
		constexpr int TexdataStringTableLump = 44;

		// texinfo flags
		constexpr std::int32_t SurfSky2d = 0x2;
		constexpr std::int32_t SurfSky = 0x4;
		/// vbsp's mark on water's surfaces
		constexpr std::int32_t SurfWarp = 0x8;
		constexpr std::int32_t SurfNoDraw = 0x80;
		constexpr std::int32_t SurfNoLight = 0x400;
		/// LEAF_FLAGS_SKY2D
		constexpr std::int16_t LeafSky2d = 0x4;

		/// Texels: whole repeats of any power-of-two texture up to this size, so coordinates stay small
		constexpr double TexturePeriod = 16384.0;
		/// What generated surfaces reflect, near enough for grass and concrete
		constexpr float Reflectivity = 0.25f;

		template <class T>
		void Append(std::vector<std::uint8_t>& bytes, const T& value)
		{
			auto at = bytes.size();
			bytes.resize(at + sizeof(T));
			std::memcpy(bytes.data() + at, &value, sizeof(T));
		}

		/// ColorRGBExp32 holding value: each channel c * 2^exponent
		std::array<std::uint8_t, 4> RgbExp(const math::Vector3d& value)
		{
			double most = std::max({value.x, value.y, value.z});
			if (!(most > 0.0))
				return {0, 0, 0, 0};
			int exponent = static_cast<int>(std::ceil(std::log2(most / 255.0)));
			exponent = std::clamp(exponent, -128, 127);
			double scale = std::ldexp(1.0, -exponent);
			auto channel = [&](double c) { return static_cast<std::uint8_t>(std::clamp(std::lround(c * scale), 0L, 255L)); };
			return {channel(value.x), channel(value.y), channel(value.z), static_cast<std::uint8_t>(static_cast<std::int8_t>(exponent))};
		}

		std::int32_t PlaneType(const math::Vector3d& normal)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				if (std::abs(normal[axis]) == 1.0)
					return axis;
			}
			double x = std::abs(normal.x), y = std::abs(normal.y), z = std::abs(normal.z);
			return x >= y && x >= z ? 3 : y >= z ? 4 : 5;
		}

		double PolygonArea(std::span<const math::Vector3d> points)
		{
			math::Vector3d sum{};
			for (std::size_t i = 2; i < points.size(); ++i)
				sum += math::Cross(points[i - 1] - points[0], points[i] - points[0]);
			return std::sqrt(math::Dot(sum, sum)) * 0.5;
		}

		struct Builder
		{
			gmxbsp::Map map;
			std::map<std::tuple<double, double, double, double>, std::int32_t> planes;
			std::map<std::string, std::int32_t, std::less<>> texdata;
			std::map<std::string, std::int32_t, std::less<>> texinfo;
			std::vector<std::uint8_t> texdataBytes;
			std::string strings;
			std::vector<std::int32_t> stringTable;

			std::int32_t Plane(const math::Vector3d& normal, double distance)
			{
				if (auto found = planes.find({normal.x, normal.y, normal.z, distance}); found != planes.end())
					return found->second;
				// vbsp's pairs: a plane, then its flip
				auto index = static_cast<std::int32_t>(map.planes.size());
				for (double sign : {1.0, -1.0})
				{
					gmxbsp::Plane plane{};
					auto n = normal * sign;
					plane.normal[0] = n.x;
					plane.normal[1] = n.y;
					plane.normal[2] = n.z;
					plane.dist = distance * sign;
					plane.type = PlaneType(n);
					planes.emplace(std::tuple{n.x, n.y, n.z, plane.dist}, static_cast<std::int32_t>(map.planes.size()));
					map.planes.push_back(plane);
				}
				return index;
			}

			std::int32_t Texdata(const std::string& material)
			{
				if (auto found = texdata.find(material); found != texdata.end())
					return found->second;
				auto index = static_cast<std::int32_t>(texdata.size());
				stringTable.push_back(static_cast<std::int32_t>(strings.size()));
				strings += material;
				strings += '\0';
				for (int i = 0; i < 3; ++i)
					Append(texdataBytes, Reflectivity);
				Append(texdataBytes, static_cast<std::int32_t>(stringTable.size() - 1));
				for (std::int32_t size : {512, 512, 512, 512})
					Append(texdataBytes, size);
				texdata.emplace(material, index);
				return index;
			}

			/// water marks a water surface, unlit
			std::int32_t Texinfo(const BrushSide& side, bool water = false)
			{
				auto key = std::format("{}|{} {} {} {} {}|{} {} {} {} {}|{}", side.material, side.u.axis.x, side.u.axis.y, side.u.axis.z,
					side.u.shift, side.u.scale, side.v.axis.x, side.v.axis.y, side.v.axis.z, side.v.shift, side.v.scale, water);
				if (auto found = texinfo.find(key); found != texinfo.end())
					return found->second;
				gmxbsp::TexInfo info{};
				const TextureAxis* axes[2] = {&side.u, &side.v};
				for (int i = 0; i < 2; ++i)
				{
					const auto& axis = *axes[i];
					auto texels = axis.axis / axis.scale;
					info.textureVecs[i][0] = texels.x;
					info.textureVecs[i][1] = texels.y;
					info.textureVecs[i][2] = texels.z;
					info.textureVecs[i][3] = axis.shift;
					auto luxels = math::Normalized(axis.axis) / GeneratedLuxelSize;
					info.lightmapVecs[i][0] = luxels.x;
					info.lightmapVecs[i][1] = luxels.y;
					info.lightmapVecs[i][2] = luxels.z;
					info.lightmapVecs[i][3] = 0.0;
				}
				auto lower = side.material;
				std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (lower == "tools/toolsskybox")
					info.flags = SurfSky | SurfNoLight;
				else if (lower == "tools/toolsskybox2d")
					info.flags = SurfSky2d | SurfNoLight;
				else if (lower.starts_with("tools/"))
					info.flags = SurfNoDraw | SurfNoLight;
				else if (water)
					info.flags = SurfWarp | SurfNoLight;
				info.texdata = Texdata(side.material);
				auto index = static_cast<std::int32_t>(map.texinfo.size());
				map.texinfo.push_back(info);
				texinfo.emplace(std::move(key), index);
				return index;
			}
		};
	}

	std::expected<CompiledChunk, std::string> CompileChunk(const ChunkContent& content, const math::Vector3d& origin,
		const SkyLight* sky)
	{
		if (content.brushes.empty() && content.mesh.Empty() && content.props.empty())
			return std::unexpected("no brushes, mesh or props");
		// in the chunk's coordinates from here on: faces are cut from squares a billion units across, and the floats a
		// stock map holds stay exact
		std::vector<Brush> local(content.brushes.begin(), content.brushes.end());
		TriangleMesh mesh;
		Append(mesh, content.mesh, -origin);
		std::vector<Prop> props = content.props;
		for (auto& prop : props)
			prop.origin -= origin;
		// the engine's loader fails a map without a brush in a leaf (its error says "no planes"): one that holds nothing
		if (local.empty())
		{
			auto corner = mesh.Empty() ? (props.empty() ? math::Vector3d{} : props.front().origin) : BoundsOf(mesh)->min;
			BrushSide hidden;
			hidden.material = "tools/toolsnodraw";
			auto placeholder = BoxBrush({corner, corner + math::Vector3d{1.0, 1.0, 1.0}}, hidden, hidden.material);
			placeholder.contents = 0;
			local.push_back(std::move(placeholder));
		}
		for (auto& brush : local)
		{
			for (auto& side : brush.sides)
			{
				side.distance -= math::Dot(side.normal, origin);
				for (auto* axis : {&side.u, &side.v})
				{
					double shift = std::fmod(axis->shift + math::Dot(origin, axis->axis) / axis->scale, TexturePeriod);
					axis->shift = shift < 0.0 ? shift + TexturePeriod : shift;
				}
			}
		}
		Builder b;
		auto& map = b.map;
		constexpr double Huge = std::numeric_limits<double>::max();
		math::Vector3d lo{Huge, Huge, Huge};
		math::Vector3d hi{-Huge, -Huge, -Huge};
		auto grow = [&](const math::Vector3d& p) {
			for (int axis = 0; axis < 3; ++axis)
			{
				lo[axis] = std::min(lo[axis], p[axis]);
				hi[axis] = std::max(hi[axis], p[axis]);
			}
		};

		// brushes and their sides, with the axial bevels box traces need
		std::vector<std::uint8_t> brushBytes;
		for (const auto& brush : local)
		{
			std::vector<std::pair<math::Vector3d, double>> sides;
			for (const auto& side : brush.sides)
				sides.emplace_back(side.normal, side.distance);
			math::Vector3d brushLo{Huge, Huge, Huge};
			math::Vector3d brushHi{-Huge, -Huge, -Huge};
			for (std::size_t s = 0; s < sides.size(); ++s)
			{
				for (const auto& p : SidePolygon(sides, s))
				{
					grow(p);
					for (int axis = 0; axis < 3; ++axis)
					{
						brushLo[axis] = std::min(brushLo[axis], p[axis]);
						brushHi[axis] = std::max(brushHi[axis], p[axis]);
					}
				}
			}
			if (brushLo.x > brushHi.x)
				continue;
			auto first = static_cast<std::int32_t>(map.brushSides.size());
			for (std::size_t s = 0; s < sides.size(); ++s)
			{
				gmxbsp::BrushSide side{};
				side.planenum = b.Plane(sides[s].first, sides[s].second);
				side.texinfo = b.Texinfo(brush.sides[s]);
				side.dispinfo = -1;
				map.brushSides.push_back(side);
			}
			for (int axis = 0; axis < 3; ++axis)
			{
				for (double sign : {1.0, -1.0})
				{
					math::Vector3d normal{};
					normal[axis] = sign;
					if (std::ranges::any_of(sides, [&](const auto& side) { return side.first == normal; }))
						continue;
					gmxbsp::BrushSide bevel{};
					bevel.planenum = b.Plane(normal, sign > 0.0 ? brushHi[axis] : -brushLo[axis]);
					bevel.texinfo = map.brushSides[static_cast<std::size_t>(first)].texinfo;
					bevel.dispinfo = -1;
					bevel.bevel = 1;
					map.brushSides.push_back(bevel);
				}
			}
			Append(brushBytes, first);
			Append(brushBytes, static_cast<std::int32_t>(map.brushSides.size()) - first);
			Append(brushBytes, brush.contents);
		}
		auto brushCount = static_cast<std::uint32_t>(brushBytes.size() / 12);
		if (brushCount == 0)
			return std::unexpected("no brush has any volume");
		for (const auto& vertex : mesh.vertices)
			grow(vertex.position);
		for (const auto& prop : props)
			grow(prop.origin);
		for (const auto& material : mesh.materials)
		{
			BrushSide side;
			side.material = material;
			b.Texinfo(side);
		}

		// faces from the drawn sides, lit as open ground. Water's top is unlit, and drawn from below too
		std::vector<std::uint8_t> lighting;
		std::vector<std::int32_t> surfedges;
		auto faces = FacesOf(local);
		std::vector<bool> water(faces.size(), false);
		std::deque<BrushSide> undersides;
		for (const auto& brush : local)
		{
			if (!(brush.contents & ContentsWater))
				continue;
			for (std::size_t f = 0, count = faces.size(); f < count; ++f)
			{
				const auto& face = faces[f];
				if (face.side < brush.sides.data() || face.side >= brush.sides.data() + brush.sides.size() || face.normal.z < 0.5)
					continue;
				water[f] = true;
				double bottom = Huge;
				for (const auto& side : brush.sides)
				{
					if (side.normal.z < -0.5)
						bottom = std::min(bottom, -side.distance);
				}
				map.leafWaterData.push_back({face.side->distance, bottom == Huge ? face.side->distance : bottom, b.Texinfo(*face.side, true), 0});
				if (brush.underside.empty())
					continue;
				auto& under = undersides.emplace_back(*face.side);
				under.normal = -face.side->normal;
				under.distance = -face.side->distance;
				under.material = brush.underside;
				BrushFace below{{face.points.rbegin(), face.points.rend()}, under.normal, &under};
				faces.push_back(std::move(below));
				water.push_back(true);
			}
		}
		for (std::size_t f = 0; f < faces.size(); ++f)
		{
			const auto& face = faces[f];
			const auto& points = face.points;
			gmxbsp::Face out{};
			out.planenum = b.Plane(face.side->normal, face.side->distance);
			out.texinfo = b.Texinfo(*face.side, water[f]);
			out.firstedge = static_cast<std::int32_t>(surfedges.size());
			out.numedges = static_cast<std::int32_t>(points.size());
			out.dispinfo = -1;
			out.surfaceFogVolumeID = -1;
			out.styles[0] = 0;
			out.styles[1] = out.styles[2] = out.styles[3] = 255;
			out.area = PolygonArea(points);
			out.origFace = -1;
			out.lightingLayers = gmxbsp::LightmapLayer;
			auto first = static_cast<std::int32_t>(map.vertexes.size());
			for (std::size_t i = 0; i < points.size(); ++i)
			{
				map.vertexes.push_back({{points[i].x, points[i].y, points[i].z}});
				gmxbsp::Edge edge{};
				edge.v[0] = first + static_cast<std::int32_t>(i);
				edge.v[1] = first + static_cast<std::int32_t>((i + 1) % points.size());
				surfedges.push_back(static_cast<std::int32_t>(map.edges.size()));
				map.edges.push_back(edge);
			}
			const auto& info = map.texinfo[static_cast<std::size_t>(out.texinfo)];
			for (int axis = 0; axis < 2; ++axis)
			{
				double low = Huge, high = -Huge;
				for (const auto& p : points)
				{
					const auto* l = info.lightmapVecs[axis];
					double s = p.x * l[0] + p.y * l[1] + p.z * l[2] + l[3];
					low = std::min(low, s);
					high = std::max(high, s);
				}
				out.lightmapMins[axis] = static_cast<std::int64_t>(std::floor(low));
				out.lightmapSize[axis] = static_cast<std::int32_t>(std::ceil(high) - std::floor(low));
			}
			if (water[f])
			{
				out.lightofs = -1;
				out.styles[0] = 255;
				map.faces.push_back(out);
				continue;
			}
			out.lightofs = static_cast<std::int32_t>(lighting.size());
			auto light = sky ? OpenGroundLight(*sky, face.normal) : math::Vector3d{1.0, 1.0, 1.0};
			auto luxel = RgbExp(light * 255.0);
			auto luxels = static_cast<std::size_t>(out.lightmapSize[0] + 1) * static_cast<std::size_t>(out.lightmapSize[1] + 1);
			for (std::size_t i = 0; i < luxels; ++i)
				lighting.insert(lighting.end(), luxel.begin(), luxel.end());
			map.faces.push_back(out);
		}

		// one node over one leaf, which holds everything; leaf 0 is the solid leaf
		auto top = b.Plane({0.0, 0.0, 1.0}, hi.z + 1.0);
		gmxbsp::Node node{};
		node.planenum = top;
		node.children[0] = node.children[1] = -2;
		for (int axis = 0; axis < 3; ++axis)
		{
			node.mins[axis] = lo[axis];
			node.maxs[axis] = hi[axis];
		}
		map.nodes.push_back(node);
		gmxbsp::Leaf solid{};
		solid.contents = ContentsSolid;
		solid.cluster = -1;
		solid.leafWaterDataID = -1;
		map.leafs.push_back(solid);
		gmxbsp::Leaf open{};
		open.cluster = 0;
		open.area = 1;
		open.flags = LeafSky2d;
		for (int axis = 0; axis < 3; ++axis)
		{
			open.mins[axis] = lo[axis];
			open.maxs[axis] = hi[axis];
		}
		open.numleaffaces = static_cast<std::uint32_t>(map.faces.size());
		open.numleafbrushes = brushCount;
		open.leafWaterDataID = map.leafWaterData.empty() ? -1 : 0;
		map.leafs.push_back(open);
		for (std::uint32_t i = 0; i < map.faces.size(); ++i)
			map.leafFaces.push_back(i);
		for (std::uint32_t i = 0; i < brushCount; ++i)
			map.leafBrushes.push_back(i);

		gmxbsp::Model model{};
		for (int axis = 0; axis < 3; ++axis)
		{
			model.mins[axis] = lo[axis];
			model.maxs[axis] = hi[axis];
		}
		model.numfaces = static_cast<std::int32_t>(map.faces.size());
		map.models.push_back(model);

		// models in the leaf are lit as over open ground
		map.leafAmbientIndex = {{0, 0}, {1, 0}};
		gmxbsp::LeafAmbientLighting sample{};
		auto cube = sky ? OpenGroundAmbient(*sky, Reflectivity) : std::array<math::Vector3d, 6>{};
		for (std::size_t face = 0; face < 6; ++face)
		{
			auto colour = RgbExp(sky ? cube[face] : math::Vector3d{1.0, 1.0, 1.0});
			std::memcpy(sample.cube + face * 4, colour.data(), 4);
		}
		for (int axis = 0; axis < 3; ++axis)
			sample.position[axis] = (lo[axis] + hi[axis]) * 0.5;
		map.leafAmbientLighting = {sample};

		auto raw = [&](int lump, std::vector<std::uint8_t> data, std::int32_t version = 0) {
			map.stock[lump].data = std::move(data);
			map.stock[lump].version = version;
		};
		std::string entities = "{\n\"classname\" \"worldspawn\"\n}\n";
		raw(EntitiesLump, {entities.c_str(), entities.c_str() + entities.size() + 1});
		raw(TexdataLump, std::move(b.texdataBytes));
		raw(TexdataStringDataLump, {b.strings.begin(), b.strings.end()});
		std::vector<std::uint8_t> table;
		for (auto offset : b.stringTable)
			Append(table, offset);
		raw(TexdataStringTableLump, std::move(table));
		std::vector<std::uint8_t> edges;
		for (auto edge : surfedges)
			Append(edges, edge);
		raw(SurfedgesLump, std::move(edges));
		raw(BrushesLump, std::move(brushBytes));
		raw(LightingLump, std::move(lighting), 1);
		// one cluster that sees itself: its PVS and PAS are the byte 1 after the offsets
		std::vector<std::uint8_t> visibility;
		Append(visibility, std::int32_t{1});
		Append(visibility, std::int32_t{12});
		Append(visibility, std::int32_t{12});
		visibility.push_back(1);
		raw(VisibilityLump, std::move(visibility));
		std::vector<std::uint8_t> areas;
		for (int area = 0; area < 2; ++area)
		{
			Append(areas, std::int32_t{0});
			Append(areas, std::int32_t{0});
		}
		raw(AreasLump, std::move(areas));
		map.stockVersions[LeafsLump] = 1;

		CompiledChunk compiled;
		std::string error;
		if (!gmxbsp::NarrowToStock(map, true, compiled.bsp, &error))
			return std::unexpected(std::format("doesn't narrow to stock: {}", error));
		compiled.hash = 14695981039346656037ull;
		for (auto byte : compiled.bsp)
			compiled.hash = (compiled.hash ^ byte) * 1099511628211ull;
		auto hash = [&](const void* data, std::size_t size) {
			for (std::size_t i = 0; i < size; ++i)
				compiled.hash = (compiled.hash ^ static_cast<const std::uint8_t*>(data)[i]) * 1099511628211ull;
		};
		if (!mesh.Empty())
		{
			auto lump = MeshLumpOf(mesh);
			hash(lump.data(), lump.size());
		}
		for (const auto& prop : props)
		{
			hash(prop.model.data(), prop.model.size());
			hash(&prop.origin, sizeof(prop.origin));
			hash(&prop.angles, sizeof(prop.angles));
			hash(&prop.scale, sizeof(prop.scale));
			hash(&prop.skin, sizeof(prop.skin));
			hash(&prop.fadeMin, sizeof(prop.fadeMin));
			hash(&prop.fadeMax, sizeof(prop.fadeMax));
		}
		compiled.mesh = std::move(mesh);
		compiled.props = std::move(props);
		compiled.bounds = {lo, hi};
		return compiled;
	}
}
