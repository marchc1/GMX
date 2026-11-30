#include "gmx/world/relight.h"

#include "gmx/world/brush_faces.h"
#include "gmx/world/displacement_grid.h"
#include "gmx/world/model_lighting.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <tuple>
#include <thread>

namespace gmx::world
{
	namespace
	{
		using math::Vector3f;

		Vector3f Add(const Vector3f& a, const Vector3f& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
		Vector3f Sub(const Vector3f& a, const Vector3f& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
		Vector3f Scale(const Vector3f& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
		Vector3f Mul(const Vector3f& a, const Vector3f& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
		float Dot(const Vector3f& a, const Vector3f& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		Vector3f Cross(const Vector3f& a, const Vector3f& b)
		{
			return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
		}
		Vector3f Normalized(const Vector3f& v)
		{
			float length = std::sqrt(Dot(v, v));
			return length > 0.0f ? Scale(v, 1.0f / length) : v;
		}
		Vector3f Narrow(const math::Vector3d& v) { return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)}; }

		/// vrad's SoftenCosine
		float Soften(float dot)
		{
			float c = std::max(dot, 0.0f);
			return (c * c + c) * 0.5f;
		}

		/// How far off a surface rays start
		constexpr float Lift = 1.0f;
		/// How far a displacement's luxels sit off the blend of its grid
		constexpr float DisplacementLift = 4.0f;
		/// Sun rays cast before deciding whether a luxel needs the rest
		constexpr int FirstSunRays = 4;
		/// With this many sky rays or more, every SkyStride-th goes first
		constexpr std::size_t AdaptiveSkyRays = 64;
		constexpr std::size_t SkyStride = 4;
		/// How far a luxel looks for the inside of the brush it's buried in
		constexpr float BuriedReach = 64.0f;
		/// vrad's EQUAL_EPSILON
		constexpr float Valid = 0.001f;
		constexpr float Far = 1.0e6f;
		/// Luxels a worker takes at a time
		constexpr std::size_t Chunk = 256;

		/// n points spread evenly over the sphere
		std::vector<Vector3f> SpherePoints(int n)
		{
			std::vector<Vector3f> points;
			points.reserve(static_cast<std::size_t>(n));
			const float golden = std::numbers::pi_v<float> * (3.0f - std::sqrt(5.0f));
			for (int i = 0; i < n; ++i)
			{
				float z = 1.0f - (2.0f * static_cast<float>(i) + 1.0f) / static_cast<float>(n);
				float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
				float a = golden * static_cast<float>(i);
				points.push_back({r * std::cos(a), r * std::sin(a), z});
			}
			return points;
		}

		/// vrad's GetBumpNormals: g_localBumpBasis turned onto the face around normal, s along the texture's s
		std::array<Vector3f, 3> BumpNormals(const Vector3f& s, const Vector3f& t, const Vector3f& flat, const Vector3f& normal)
		{
			bool leftHanded = Dot(flat, Cross(s, t)) < 0.0f;
			auto b1 = Normalized(Cross(normal, s));
			auto b0 = Normalized(Cross(b1, normal));
			if (leftHanded)
				b1 = Scale(b1, -1.0f);
			constexpr float SqrtTwoThirds = 0.81649658f;
			constexpr float OneOverSqrt6 = 0.40824829f;
			constexpr float OneOverSqrt2 = 0.70710678f;
			constexpr float OneOverSqrt3 = 0.57735027f;
			const Vector3f local[3] = {{SqrtTwoThirds, 0.0f, OneOverSqrt3}, {-OneOverSqrt6, OneOverSqrt2, OneOverSqrt3},
				{-OneOverSqrt6, -OneOverSqrt2, OneOverSqrt3}};
			std::array<Vector3f, 3> out;
			for (int i = 0; i < 3; ++i)
				out[i] = Add(Add(Scale(b0, local[i].x), Scale(b1, local[i].y)), Scale(normal, local[i].z));
			return out;
		}

		// contents
		constexpr std::int32_t MaskOpaque = 0x1 | 0x80 | 0x4000;
		constexpr std::int32_t ContentsLadder = 0x20000000;
		// texinfo flags: 2D and 3D sky
		constexpr std::int32_t SurfSky = 0x4 | 0x2;
		constexpr int TexdataLump = 2;
		constexpr int VertNormalsLump = 30;
		constexpr std::size_t TexdataSize = 32;
		constexpr int BrushesLump = 18;
		/// dbrush_t: first side, side count, contents
		constexpr std::size_t BrushSize = 12;

		Vector3f ReflectivityOf(const gmxbsp::Map& map, int texinfo)
		{
			if (texinfo < 0 || static_cast<std::size_t>(texinfo) >= map.texinfo.size())
				return {0.5f, 0.5f, 0.5f};
			const auto& texdata = map.stock[TexdataLump].data;
			auto at = static_cast<std::size_t>(map.texinfo[texinfo].texdata) * TexdataSize;
			if (at + sizeof(Vector3f) > texdata.size())
				return {0.5f, 0.5f, 0.5f};
			Vector3f r;
			std::memcpy(&r, texdata.data() + at, sizeof(r));
			return r;
		}

		/// A point on a convex face's plane moved inside the face, a little in from its edges: vrad keeps a luxel's sample
		/// on its face, so it isn't inside a neighbouring wall
		math::Vector3d OntoFace(const math::Vector3d& point, const std::vector<math::Vector3d>& polygon)
		{
			constexpr double Inset = 1.0;
			if (polygon.size() < 3)
				return point;
			math::Vector3d centre{};
			for (const auto& p : polygon)
				centre += p;
			centre = centre / static_cast<double>(polygon.size());
			bool inside = true;
			for (std::size_t i = 0; i < polygon.size() && inside; ++i)
			{
				const auto& a = polygon[i];
				const auto& b = polygon[(i + 1) % polygon.size()];
				auto edge = b - a;
				// the side of the edge the centre is on is inside
				auto across = centre - a - edge * (math::Dot(centre - a, edge) / std::max(math::Dot(edge, edge), 1e-12));
				inside = math::Dot(point - a, across) >= 0.0;
			}
			if (inside)
				return point;
			math::Vector3d best = polygon[0];
			double bestDistance = 1e300;
			for (std::size_t i = 0; i < polygon.size(); ++i)
			{
				const auto& a = polygon[i];
				auto edge = polygon[(i + 1) % polygon.size()] - a;
				double t = std::clamp(math::Dot(point - a, edge) / std::max(math::Dot(edge, edge), 1e-12), 0.0, 1.0);
				auto onEdge = a + edge * t;
				auto offset = point - onEdge;
				if (double d = math::Dot(offset, offset); d < bestDistance)
				{
					bestDistance = d;
					best = onEdge;
				}
			}
			auto in = centre - best;
			double length = std::sqrt(math::Dot(in, in));
			return length > Inset ? best + in * (Inset / length) : centre;
		}

		/// GetPhongNormal: the corners' normals blended at a point on a convex face, in the triangle of the fan from its
		/// first corner that holds it (the nearest one when none quite does)
		Vector3f PhongNormal(const math::Vector3d& point, const std::vector<math::Vector3d>& polygon, std::span<const Vector3f> normals,
			const Vector3f& flat)
		{
			if (polygon.size() < 3 || normals.size() != polygon.size())
				return flat;
			float best = -std::numeric_limits<float>::max();
			Vector3f blended = flat;
			for (std::size_t k = 1; k + 1 < polygon.size(); ++k)
			{
				auto v0 = polygon[k] - polygon[0];
				auto v1 = polygon[k + 1] - polygon[0];
				auto v2 = point - polygon[0];
				double d00 = math::Dot(v0, v0), d01 = math::Dot(v0, v1), d11 = math::Dot(v1, v1);
				double d20 = math::Dot(v2, v0), d21 = math::Dot(v2, v1);
				double denominator = d00 * d11 - d01 * d01;
				if (std::abs(denominator) < 1e-12)
					continue;
				auto v = static_cast<float>((d11 * d20 - d01 * d21) / denominator);
				auto w = static_cast<float>((d00 * d21 - d01 * d20) / denominator);
				float u = 1.0f - v - w;
				float worst = std::min({u, v, w});
				if (worst <= best)
					continue;
				best = worst;
				blended = Add(Add(Scale(normals[0], u), Scale(normals[k], v)), Scale(normals[k + 1], w));
				if (worst >= 0.0f)
					break;
			}
			return Dot(blended, blended) > 0.0f ? Normalized(blended) : flat;
		}

		/// x, y, z solving the three planes' equations n . p = d, by Cramer's rule
		std::optional<math::Vector3d> Solve(const math::Vector3d n[3], const double d[3])
		{
			auto det = math::Dot(n[0], math::Cross(n[1], n[2]));
			if (std::abs(det) < 1e-12)
				return std::nullopt;
			return (math::Cross(n[1], n[2]) * d[0] + math::Cross(n[2], n[0]) * d[1] + math::Cross(n[0], n[1]) * d[2]) / det;
		}
	}

	IslandRelighter::Occluders IslandRelighter::OccludersOf(const gmxbsp::Map& map)
	{
		// vrad's AddBrushesForRayTrace: the world's opaque brushes but ladders, without their sky sides, and its
		// displacements. Not the 3D skybox's, nor the sky shell's brushes (any with a sky side), which are gone in the world
		Occluders out;
		if (map.models.empty())
			return out;
		int skybox = SkyboxArea(map);
		const auto& brushes = map.stock[BrushesLump].data;
		auto brushCount = brushes.size() / BrushSize;
		std::vector<bool> taken(brushCount, false);
		std::vector<int> pending{map.models[0].headnode};
		while (!pending.empty())
		{
			int node = pending.back();
			pending.pop_back();
			if (node >= 0)
			{
				if (static_cast<std::size_t>(node) >= map.nodes.size())
					continue;
				pending.push_back(map.nodes[node].children[0]);
				pending.push_back(map.nodes[node].children[1]);
				continue;
			}
			auto leafIndex = static_cast<std::size_t>(-1 - node);
			if (leafIndex >= map.leafs.size())
				continue;
			const auto& leaf = map.leafs[leafIndex];
			if (skybox >= 0 && leaf.area == skybox)
				continue;
			for (std::uint32_t k = 0; k < leaf.numleafbrushes; ++k)
			{
				auto at = static_cast<std::size_t>(leaf.firstleafbrush) + k;
				if (at < map.leafBrushes.size() && map.leafBrushes[at] < brushCount)
					taken[map.leafBrushes[at]] = true;
			}
		}
		for (std::size_t b = 0; b < brushCount; ++b)
		{
			if (!taken[b])
				continue;
			std::int32_t record[3];
			std::memcpy(record, brushes.data() + b * BrushSize, sizeof(record));
			auto [firstSide, sideCount, contents] = std::tuple{record[0], record[1], record[2]};
			if (!(contents & MaskOpaque) || (contents & ContentsLadder) || firstSide < 0 || sideCount <= 0 ||
				static_cast<std::size_t>(firstSide) + static_cast<std::size_t>(sideCount) > map.brushSides.size())
				continue;
			std::vector<std::pair<math::Vector3d, double>> planes;
			std::vector<const gmxbsp::BrushSide*> sides;
			bool shell = false;
			for (int k = 0; k < sideCount; ++k)
			{
				const auto& side = map.brushSides[static_cast<std::size_t>(firstSide + k)];
				if (side.texinfo >= 0 && static_cast<std::size_t>(side.texinfo) < map.texinfo.size() &&
					(map.texinfo[side.texinfo].flags & SurfSky))
					shell = true;
				if (side.bevel || side.planenum < 0 || static_cast<std::size_t>(side.planenum) >= map.planes.size())
					continue;
				const auto& plane = map.planes[side.planenum];
				planes.push_back({{plane.normal[0], plane.normal[1], plane.normal[2]}, plane.dist});
				sides.push_back(&side);
			}
			if (shell)
			{
				// its sky sides: a ray reaching one reaches the sky, as in vrad
				for (std::size_t k = 0; k < planes.size(); ++k)
				{
					auto texinfo = sides[k]->texinfo;
					if (texinfo < 0 || static_cast<std::size_t>(texinfo) >= map.texinfo.size() || !(map.texinfo[texinfo].flags & SurfSky))
						continue;
					auto polygon = SidePolygon(planes, k);
					for (std::size_t p = 2; p < polygon.size(); ++p)
					{
						out.sky.push_back(Narrow(polygon[0]));
						out.sky.push_back(Narrow(polygon[p - 1]));
						out.sky.push_back(Narrow(polygon[p]));
					}
				}
				continue;
			}
			for (std::size_t k = 0; k < planes.size(); ++k)
			{
				// a displacement's side: the displacement stands in for it
				if (sides[k]->dispinfo > 0)
					continue;
				auto polygon = SidePolygon(planes, k);
				auto reflectivity = ReflectivityOf(map, sides[k]->texinfo);
				for (std::size_t p = 2; p < polygon.size(); ++p)
				{
					out.corners.push_back(Narrow(polygon[0]));
					out.corners.push_back(Narrow(polygon[p - 1]));
					out.corners.push_back(Narrow(polygon[p]));
					out.reflectivity.push_back(reflectivity);
				}
			}
		}
		const auto& world = map.models[0];
		for (auto f = static_cast<std::size_t>(world.firstface);
			 f < static_cast<std::size_t>(world.firstface + world.numfaces) && f < map.faces.size(); ++f)
		{
			const auto& face = map.faces[f];
			if (face.dispinfo < 0)
				continue;
			// leaves don't list displacements: the leaf at its middle says whether it's in the 3D skybox
			if (skybox >= 0)
			{
				math::Vector3d middle{};
				for (const auto& point : FacePoints(map, face))
					middle += point * 0.25;
				auto leaf = LeafAt(map, middle);
				if (leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size() && map.leafs[leaf].area == skybox)
					continue;
			}
			auto grid = DisplacementOf(map, face);
			if (!grid)
				continue;
			auto reflectivity = ReflectivityOf(map, face.texinfo);
			auto triangles = DisplacementTriangles(grid->size);
			for (std::size_t t = 0; t + 2 < triangles.size(); t += 3)
			{
				for (std::size_t m = 0; m < 3; ++m)
					out.corners.push_back(Narrow(grid->positions[static_cast<std::size_t>(triangles[t + m])]));
				out.reflectivity.push_back(reflectivity);
			}
		}
		return out;
	}

	IslandRelighter::Occluders IslandRelighter::Split(Occluders occluders)
	{
		constexpr float LongestEdge = 1024.0f;
		Occluders out;
		std::vector<std::array<Vector3f, 3>> pending;
		for (std::size_t t = 0; t < occluders.reflectivity.size(); ++t)
		{
			pending.push_back({occluders.corners[t * 3], occluders.corners[t * 3 + 1], occluders.corners[t * 3 + 2]});
			while (!pending.empty())
			{
				auto tri = pending.back();
				pending.pop_back();
				// the longest side, split at its middle
				int longest = 0;
				float length = 0.0f;
				for (int e = 0; e < 3; ++e)
				{
					auto d = Sub(tri[(e + 1) % 3], tri[e]);
					if (float l = Dot(d, d); l > length)
					{
						length = l;
						longest = e;
					}
				}
				if (length <= LongestEdge * LongestEdge)
				{
					out.corners.insert(out.corners.end(), tri.begin(), tri.end());
					out.reflectivity.push_back(occluders.reflectivity[t]);
					continue;
				}
				const auto& a = tri[longest];
				const auto& b = tri[(longest + 1) % 3];
				const auto& c = tri[(longest + 2) % 3];
				auto middle = Scale(Add(a, b), 0.5f);
				// same winding
				pending.push_back({a, middle, c});
				pending.push_back({middle, b, c});
			}
		}
		out.sky = std::move(occluders.sky);
		return out;
	}

	IslandRelighter::IslandRelighter(const gmxbsp::Map& map, const IslandMesh& mesh, bool hdr)
		: IslandRelighter(map, mesh, hdr, Split(OccludersOf(map)))
	{
	}

	IslandRelighter::IslandRelighter(const gmxbsp::Map& map, const IslandMesh& mesh, bool hdr, Occluders&& occluders)
		: scene_(occluders.corners), skyScene_(occluders.sky), reflectivity_(std::move(occluders.reflectivity)),
		  visibility_(ModelLighting::FromMap(map, hdr))
	{
		for (std::size_t i = 0; i + 2 < occluders.corners.size(); i += 3)
		{
			const auto& a = occluders.corners[i];
			const auto& b = occluders.corners[i + 1];
			const auto& c = occluders.corners[i + 2];
			// clockwise from their front
			triangleNormals_.push_back(Normalized(Cross(Sub(c, a), Sub(b, a))));
			triangleCentres_.push_back(Scale(Add(Add(a, b), c), 1.0f / 3.0f));
			triangleClusters_.push_back(ClusterAt(Add(triangleCentres_.back(), Scale(triangleNormals_.back(), Lift))));
		}
		for (const auto& page : mesh.pages)
			pages_.push_back({page.width, page.height, {}, page.bumped});

		const auto& worldLights = hdr && !map.worldLightsHdr.empty() ? map.worldLightsHdr : map.worldLights;
		for (const auto& w : worldLights)
		{
			// the island's sun and sky are the world's. Switchable lights are lit, as they start in game
			if (w.type == EmitSkylight || w.type == EmitSkyAmbient || w.type == EmitQuakeLight)
				continue;
			Source light;
			light.origin = Narrow({w.origin[0], w.origin[1], w.origin[2]});
			// the lump has them as a luxel's linear value, the sky as 255 times that
			light.intensity = Scale({w.intensity[0], w.intensity[1], w.intensity[2]}, 255.0f);
			light.normal = {w.normal[0], w.normal[1], w.normal[2]};
			light.type = w.type;
			light.stopdot = w.stopdot;
			light.stopdot2 = w.stopdot2;
			light.exponent = w.exponent;
			light.constantAttn = w.constantAttn;
			light.linearAttn = w.linearAttn;
			light.quadraticAttn = w.quadraticAttn;
			light.cluster = w.cluster;
			lights_.push_back(light);
		}

		// vertex normals are handed out a face at a time, in face order, one per vertex
		const auto& vertNormals = map.stock[VertNormalsLump].data;
		std::vector<std::size_t> firstNormal(map.faces.size(), 0);
		for (std::size_t i = 0, next = 0; i < map.faces.size(); ++i)
		{
			firstNormal[i] = next;
			next += static_cast<std::size_t>(std::max(map.faces[i].numedges, 0));
		}

		for (const auto& lightmap : mesh.lightmaps)
		{
			const auto& face = map.faces[lightmap.face];
			const auto& texinfo = map.texinfo[face.texinfo];
			const auto& plane = map.planes[face.planenum];
			// a face's plane faces its way, side or not, as vrad takes it
			math::Vector3d flat{plane.normal[0], plane.normal[1], plane.normal[2]};
			// its corners' normals, smoothed across the faces of a curve
			std::vector<Vector3f> cornerNormals;
			for (int e = 0; e < face.numedges && face.dispinfo < 0; ++e)
			{
				auto at = firstNormal[lightmap.face] + static_cast<std::size_t>(e);
				Vector3f normal = Narrow(flat);
				if (at < map.vertNormalIndices.size() && (map.vertNormalIndices[at] + 1) * sizeof(Vector3f) <= vertNormals.size())
					std::memcpy(&normal, vertNormals.data() + map.vertNormalIndices[at] * sizeof(Vector3f), sizeof(Vector3f));
				cornerNormals.push_back(normal);
			}
			Vector3f s = Narrow({texinfo.textureVecs[0][0], texinfo.textureVecs[0][1], texinfo.textureVecs[0][2]});
			Vector3f t = Narrow({texinfo.textureVecs[1][0], texinfo.textureVecs[1][1], texinfo.textureVecs[1][2]});
			auto pageWidth = static_cast<std::size_t>(mesh.pages[static_cast<std::size_t>(lightmap.page)].width);
			std::optional<DisplacementGrid> grid;
			std::vector<math::Vector3d> polygon;
			if (face.dispinfo >= 0)
			{
				grid = DisplacementOf(map, face);
				if (!grid)
					continue;
			}
			else
				polygon = FacePoints(map, face);
			grids_.push_back({lightmap.width, lightmap.height,
				std::vector<std::int32_t>(static_cast<std::size_t>(lightmap.width) * static_cast<std::size_t>(lightmap.height), -1)});
			for (int y = 0; y < lightmap.height; ++y)
			{
				for (int x = 0; x < lightmap.width; ++x)
				{
					Luxel luxel;
					luxel.grid = static_cast<std::uint32_t>(grids_.size() - 1);
					luxel.x = static_cast<std::uint16_t>(x);
					luxel.y = static_cast<std::uint16_t>(y);
					luxel.page = lightmap.page;
					luxel.texel = static_cast<std::size_t>(lightmap.y + y) * pageWidth + static_cast<std::size_t>(lightmap.x + x);
					luxel.stride = static_cast<std::size_t>(lightmap.width);
					luxel.bumped = lightmap.bumped;
					if (grid)
					{
						// bilinear across the grid, luxel s at grid s * (size - 1) / (width - 1)
						int last = grid->size - 1;
						double gx = lightmap.width > 1 ? static_cast<double>(x) * last / (lightmap.width - 1) : 0.0;
						double gy = lightmap.height > 1 ? static_cast<double>(y) * last / (lightmap.height - 1) : 0.0;
						int j = std::min(static_cast<int>(gx), last - 1);
						int i = std::min(static_cast<int>(gy), last - 1);
						double fx = gx - j;
						double fy = gy - i;
						auto at = [&](int ii, int jj) { return grid->positions[static_cast<std::size_t>(ii * grid->size + jj)]; };
						auto position = (at(i, j) * (1 - fx) + at(i, j + 1) * fx) * (1 - fy) + (at(i + 1, j) * (1 - fx) + at(i + 1, j + 1) * fx) * fy;
						auto normal = (DisplacementNormal(*grid, i, j) * (1 - fx) + DisplacementNormal(*grid, i, j + 1) * fx) * (1 - fy) +
							(DisplacementNormal(*grid, i + 1, j) * (1 - fx) + DisplacementNormal(*grid, i + 1, j + 1) * fx) * fy;
						luxel.normal = Normalized(Narrow(normal));
						// the blend can be under the grid's triangles where it bends: out of them, or it shades itself
						luxel.position = Add(Narrow(position), Scale(luxel.normal, DisplacementLift));
					}
					else
					{
						// on the face's plane, where its lightmap vectors give luxel x, y (centres at mins + x)
						math::Vector3d n[3] = {{texinfo.lightmapVecs[0][0], texinfo.lightmapVecs[0][1], texinfo.lightmapVecs[0][2]},
							{texinfo.lightmapVecs[1][0], texinfo.lightmapVecs[1][1], texinfo.lightmapVecs[1][2]},
							{plane.normal[0], plane.normal[1], plane.normal[2]}};
						double d[3] = {static_cast<double>(face.lightmapMins[0] + x) - texinfo.lightmapVecs[0][3],
							static_cast<double>(face.lightmapMins[1] + y) - texinfo.lightmapVecs[1][3], plane.dist};
						auto position = Solve(n, d);
						if (!position)
							continue;
						auto onFace = OntoFace(*position, polygon);
						luxel.position = Narrow(onFace);
						luxel.normal = PhongNormal(onFace, polygon, cornerNormals, Narrow(flat));
					}
					if (luxel.bumped)
						luxel.bump = BumpNormals(s, t, Narrow(flat), luxel.normal);
					luxel.cluster = ClusterAt(Add(luxel.position, Scale(luxel.normal, Lift)));
					grids_.back().luxels[static_cast<std::size_t>(y) * static_cast<std::size_t>(lightmap.width) + static_cast<std::size_t>(x)] =
						static_cast<std::int32_t>(luxels_.size());
					luxels_.push_back(luxel);
				}
			}
		}
	}

	int IslandRelighter::ClusterAt(const Vector3f& point) const
	{
		return visibility_.ClusterOf(visibility_.LeafAt({point.x, point.y, point.z}));
	}

	bool IslandRelighter::Buried(const Luxel& luxel) const
	{
		Vector3f tangent = Normalized(std::abs(luxel.normal.z) < 0.9f ? Cross(luxel.normal, {0, 0, 1}) : Cross(luxel.normal, {1, 0, 0}));
		Vector3f bitangent = Cross(luxel.normal, tangent);
		auto origin = Add(luxel.position, Scale(luxel.normal, Lift));
		const Vector3f directions[] = {luxel.normal, Normalized(Add(luxel.normal, tangent)), Normalized(Sub(luxel.normal, tangent)),
			Normalized(Add(luxel.normal, bitangent)), Normalized(Sub(luxel.normal, bitangent))};
		int inside = 0;
		for (const auto& direction : directions)
		{
			auto hit = scene_.Closest(origin, direction, BuriedReach);
			if (hit && Dot(triangleNormals_[hit->triangle], direction) > 0.0f)
				++inside;
		}
		return inside * 2 > static_cast<int>(std::size(directions));
	}

	bool IslandRelighter::BlocksSky(const Vector3f& origin, const Vector3f& direction, float maxDistance) const
	{
		if (auto shell = skyScene_.Closest(origin, direction, maxDistance))
			maxDistance = shell->distance;
		return scene_.Occluded(origin, direction, maxDistance);
	}

	std::array<Vector3f, 4> IslandRelighter::Direct(const Vector3f& position, const Vector3f& normal,
		const std::array<Vector3f, 3>* bump, const SkyLight& sky, const Sampling& sampling, int cluster, unsigned terms) const
	{
		std::array<Vector3f, 4> out{};
		auto origin = Add(position, Scale(normal, Lift));

		// the sun: GatherSampleSkyLightSSE
		Vector3f sunColor = (terms & SunTerm) ? Narrow(sky.sun) : Vector3f{};
		Vector3f toSun = Scale(Narrow(sky.direction), -1.0f);
		float dot = std::max(Dot(normal, toSun), 0.0f);
		if (dot > 0.0f && (sunColor.x > 0.0f || sunColor.y > 0.0f || sunColor.z > 0.0f))
		{
			int samples = sky.sunSpread > 0.0 ? std::max(1, sampling.sunRays) : 1;
			static const auto jitter = SpherePoints(30);
			auto sees = [&](int k) {
				auto direction = toSun;
				// spread round the disc from the first few
				if (k > 0)
					direction = Normalized(Add(toSun, Scale(jitter[static_cast<std::size_t>(k * 7) % jitter.size()], static_cast<float>(sky.sunSpread))));
				return direction.z > 0.0f && !BlocksSky(origin, direction, Far) ? 1.0f : 0.0f;
			};
			// the rest only where the first few disagree: the shadow's soft edge
			int first = std::min(samples, FirstSunRays);
			float visible = 0.0f;
			for (int k = 0; k < first; ++k)
				visible += sees(k);
			int cast = first;
			if (visible > 0.0f && visible < static_cast<float>(first))
			{
				for (int k = first; k < samples; ++k)
					visible += sees(k);
				cast = samples;
			}
			float see = visible / static_cast<float>(cast);
			out[0] = Add(out[0], Scale(sunColor, dot * see));
			if (bump)
			{
				// GMod softens the sun's bump dots always (vrad_dll 0x18001f91b in 2026.09.17)
				for (int i = 0; i < 3; ++i)
					out[i + 1] = Add(out[i + 1], Scale(sunColor, Soften(Dot((*bump)[i], toSun)) * see));
			}
		}

		// the sky: GatherSampleAmbientSkySSE, the share of the hemisphere's dot products that reaches the sky
		Vector3f ambient = (terms & SkyTerm) ? Narrow(sky.ambient) : Vector3f{};
		if (ambient.x > 0.0f || ambient.y > 0.0f || ambient.z > 0.0f)
		{
			const auto& dome = sampling.sky;
			float sumdot = 0.0f;
			float possible[4] = {};
			float seen[4] = {};
			bool anyOpen = false;
			bool anyBlocked = false;
			enum class Guess { Trace, Open, Blocked };
			auto visit = [&](const Vector3f& direction, Guess guess) {
				float dots[4] = {Dot(normal, direction), 0.0f, 0.0f, 0.0f};
				if (dots[0] <= Valid)
					return;
				sumdot += dots[0];
				possible[0] += 1.0f;
				if (bump)
				{
					for (int i = 0; i < 3; ++i)
					{
						float d = Dot((*bump)[i], direction);
						dots[i + 1] = d > Valid ? d : 0.0f;
						possible[i + 1] += d > Valid ? 1.0f : 0.0f;
					}
				}
				// past the island going down is the world's ground, not sky
				if (direction.z <= 0.0f)
					return;
				bool open = guess == Guess::Open;
				if (guess == Guess::Trace)
				{
					open = !BlocksSky(origin, direction, Far);
					(open ? anyOpen : anyBlocked) = true;
				}
				if (open)
				{
					for (int i = 0; i < 4; ++i)
						seen[i] += dots[i];
				}
			};
			// every few directions first: where they all agree, the rest are taken to agree too
			std::size_t stride = dome.size() >= AdaptiveSkyRays ? SkyStride : 1;
			for (std::size_t k = 0; k < dome.size(); k += stride)
				visit(dome[k], Guess::Trace);
			auto rest = anyOpen && anyBlocked ? Guess::Trace : anyOpen ? Guess::Open : Guess::Blocked;
			for (std::size_t k = 0; k < dome.size() && stride > 1; ++k)
			{
				if (k % stride != 0)
					visit(dome[k], rest);
			}
			for (int i = 0; i < (bump ? 4 : 1); ++i)
			{
				if (sumdot <= 0.0f || possible[i] <= 0.0f)
					continue;
				float factor = seen[i] / (sumdot * possible[i] / possible[0]);
				out[i] = Add(out[i], Scale(ambient, factor));
			}
		}

		// the island's lights: GatherSampleStandardLightSSE
		for (const auto& light : lights_)
		{
			if (!(terms & (light.type == EmitSurface ? SurfaceTerm : LampTerm)) || !visibility_.ClusterSees(cluster, light.cluster))
				continue;
			auto delta = Sub(light.origin, position);
			float distance2 = Dot(delta, delta);
			float distance = std::sqrt(distance2);
			if (distance <= 0.0f)
				continue;
			auto direction = Scale(delta, 1.0f / distance);
			float facing = std::max(Dot(normal, direction), 0.0f);
			if (facing <= 0.0f && !bump)
				continue;
			float evaluated = std::max(distance, 1.0f);
			float falloff = 0.0f;
			auto source = light.origin;
			switch (light.type)
			{
			case EmitPoint:
				falloff = 1.0f / (light.constantAttn + light.linearAttn * evaluated + light.quadraticAttn * evaluated * evaluated);
				break;
			case EmitSurface:
				falloff = std::max(-Dot(direction, light.normal), 0.0f) / distance2;
				source = Add(source, Scale(light.normal, 0.03125f));
				break;
			case EmitSpotlight:
			{
				float dot2 = -Dot(direction, light.normal);
				if (dot2 <= light.stopdot2)
					continue;
				falloff = dot2 / (light.constantAttn + light.linearAttn * evaluated + light.quadraticAttn * evaluated * evaluated);
				if (dot2 <= light.stopdot)
				{
					float mult = std::clamp((dot2 - light.stopdot2) / (light.stopdot - light.stopdot2), 0.0f, 1.0f);
					if (light.exponent != 0.0f && light.exponent != 1.0f)
						mult = std::pow(mult, light.exponent);
					falloff *= mult;
				}
				break;
			}
			default:
				continue;
			}
			if (!(falloff > 0.0f))
				continue;
			auto strength = Scale(light.intensity, falloff);
			// too dim to show in a luxel
			if (std::max({strength.x, strength.y, strength.z}) < 0.5f)
				continue;
			auto toSource = Sub(source, origin);
			float reach = std::sqrt(Dot(toSource, toSource));
			if (reach > 0.0f && scene_.Occluded(origin, Scale(toSource, 1.0f / reach), reach - Lift))
				continue;
			out[0] = Add(out[0], Scale(strength, facing));
			if (bump)
			{
				for (int i = 0; i < 3; ++i)
					out[i + 1] = Add(out[i + 1], Scale(strength, std::max(Dot((*bump)[i], direction), 0.0f)));
			}
		}
		if (!bump)
			out[1] = out[2] = out[3] = out[0];
		return out;
	}

	Vector3f IslandRelighter::Bounce(const Vector3f& position, const Vector3f& normal, const std::vector<Vector3f>& bounced, int rays,
		float spin) const
	{
		Vector3f tangent = Normalized(std::abs(normal.z) < 0.9f ? Cross(normal, {0, 0, 1}) : Cross(normal, {1, 0, 0}));
		Vector3f bitangent = Cross(normal, tangent);
		auto origin = Add(position, Scale(normal, Lift));
		Vector3f sum{};
		for (int k = 0; k < rays; ++k)
		{
			float u = (static_cast<float>(k) + 0.5f) / static_cast<float>(rays);
			float r = std::sqrt(u);
			float a = static_cast<float>(k) * 2.39996323f + spin;
			auto direction = Add(Add(Scale(tangent, r * std::cos(a)), Scale(bitangent, r * std::sin(a))),
				Scale(normal, std::sqrt(std::max(0.0f, 1.0f - u))));
			float reach = Far;
			if (auto shell = skyScene_.Closest(origin, direction, Far))
				reach = shell->distance;
			auto hit = scene_.Closest(origin, direction, reach);
			if (!hit || Dot(triangleNormals_[hit->triangle], direction) >= 0.0f)
				continue;
			sum = Add(sum, bounced[hit->triangle]);
		}
		return Scale(sum, 1.0f / static_cast<float>(std::max(rays, 1)));
	}

	std::optional<RelitIsland> IslandRelighter::Light(const SkyLight& sky, const RelightQuality& quality, int threads,
		const std::atomic<bool>& stop, std::span<const math::Vector3d> probes, const std::function<void()>& onWorker) const
	{
		threads = std::max(1, threads);
		Sampling sampling{quality.sunRays, SpherePoints(std::max(1, quality.skyRays))};
		Sampling coarse{CoarseRelight.sunRays, SpherePoints(CoarseRelight.skyRays)};
		auto parallel = [&](std::size_t count, auto&& work) {
			std::atomic<std::size_t> next{0};
			std::vector<std::jthread> pool;
			for (int t = 0; t < threads; ++t)
			{
				pool.emplace_back([&] {
					if (onWorker)
						onWorker();
					for (;;)
					{
						if (stop.load(std::memory_order_relaxed))
							return;
						auto begin = next.fetch_add(Chunk);
						if (begin >= count)
							return;
						for (auto i = begin; i < std::min(count, begin + Chunk); ++i)
							work(i);
					}
				});
			}
		};

		// light reaching each triangle, for what it bounces
		std::vector<Vector3f> bounced;
		if (quality.bounceRays > 0 || !probes.empty())
		{
			bounced.resize(triangleNormals_.size());
			parallel(triangleNormals_.size(), [&](std::size_t i) {
				auto direct = Direct(triangleCentres_[i], triangleNormals_[i], nullptr, sky, coarse, triangleClusters_[i])[0];
				bounced[i] = Mul(direct, reflectivity_[i]);
			});
			if (stop)
				return std::nullopt;
		}

		RelitIsland relit{pages_, std::vector<LightCube>(probes.size())};
		auto& pages = relit.pages;
		for (auto& page : pages)
			page.texels.resize(static_cast<std::size_t>(page.width) * static_cast<std::size_t>(page.height));
		// the sky and the bounce: slow, and smooth across a face
		auto gentle = [&](std::size_t i) {
			const auto& luxel = luxels_[i];
			auto light = Direct(luxel.position, luxel.normal, luxel.bumped ? &luxel.bump : nullptr, sky, sampling, luxel.cluster, SkyTerm);
			if (quality.bounceRays > 0)
			{
				// one bounce, each ray bringing back what the triangle it hits reflects; a rotation per luxel, so
				// neighbours don't share their misses
				float spin = static_cast<float>((i * 2654435761u) % 6283) / 1000.0f;
				auto indirect = Bounce(luxel.position, luxel.normal, bounced, quality.bounceRays, spin);
				for (auto& value : light)
					value = Add(value, indirect);
			}
			return light;
		};
		// at half resolution, the luxels at even x and y and on the last row and column
		auto worked = [&](const Luxel& luxel) {
			const auto& grid = grids_[luxel.grid];
			return !quality.halfResolution || ((luxel.x % 2 == 0 || luxel.x + 1 == grid.width) && (luxel.y % 2 == 0 || luxel.y + 1 == grid.height));
		};
		std::call_once(buriedOnce_, [&] {
			buried_.assign(luxels_.size(), 0);
			parallel(luxels_.size(), [&](std::size_t i) { buried_[i] = Buried(luxels_[i]) ? 1 : 0; });
		});
		std::vector<std::array<Vector3f, 4>> smooth(luxels_.size());
		parallel(luxels_.size(), [&](std::size_t i) {
			if (worked(luxels_[i]))
				smooth[i] = gentle(i);
		});
		if (stop)
			return std::nullopt;

		parallel(luxels_.size(), [&](std::size_t i) {
			const auto& luxel = luxels_[i];
			auto light = Direct(luxel.position, luxel.normal, luxel.bumped ? &luxel.bump : nullptr, sky, sampling, luxel.cluster,
				SunTerm | LampTerm | SurfaceTerm);
			auto between = smooth[i];
			if (!worked(luxel))
			{
				// the worked luxels either side of it, each way it isn't on one
				const auto& grid = grids_[luxel.grid];
				int xs[2] = {luxel.x, luxel.x};
				int ys[2] = {luxel.y, luxel.y};
				if (luxel.x % 2 != 0 && luxel.x + 1 != grid.width)
					xs[0] = luxel.x - 1, xs[1] = luxel.x + 1;
				if (luxel.y % 2 != 0 && luxel.y + 1 != grid.height)
					ys[0] = luxel.y - 1, ys[1] = luxel.y + 1;
				between = {};
				float weight = 0.0f;
				for (int y : ys)
				{
					for (int x : xs)
					{
						auto at = grid.luxels[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x)];
						if (at < 0 || buried_[static_cast<std::size_t>(at)])
							continue;
						for (std::size_t m = 0; m < 4; ++m)
							between[m] = Add(between[m], smooth[static_cast<std::size_t>(at)][m]);
						weight += 1.0f;
					}
				}
				if (weight > 0.0f)
				{
					for (auto& value : between)
						value = Scale(value, 1.0f / weight);
				}
				else
					between = gentle(i);
			}
			for (std::size_t m = 0; m < 4; ++m)
				light[m] = Add(light[m], between[m]);
			auto& texels = pages[static_cast<std::size_t>(luxel.page)].texels;
			for (int m = 0; m < (luxel.bumped ? 4 : 1); ++m)
				texels[luxel.texel + static_cast<std::size_t>(m) * luxel.stride] = Scale(light[static_cast<std::size_t>(m)], 1.0f / 255.0f);
		});
		if (stop)
			return std::nullopt;

		// a buried luxel can't be seen, but texture filtering blends it into the ones beside it: it takes the nearest
		// unburied luxel's light on its face
		parallel(luxels_.size(), [&](std::size_t i) {
			if (!buried_[i])
				return;
			const auto& luxel = luxels_[i];
			const auto& grid = grids_[luxel.grid];
			int best = -1;
			int bestDistance = std::numeric_limits<int>::max();
			for (int ring = 1; ring < std::max(grid.width, grid.height) && best < 0; ++ring)
			{
				for (int y = luxel.y - ring; y <= luxel.y + ring; ++y)
				{
					for (int x = luxel.x - ring; x <= luxel.x + ring; ++x)
					{
						if (x < 0 || y < 0 || x >= grid.width || y >= grid.height || (std::abs(x - luxel.x) != ring && std::abs(y - luxel.y) != ring))
							continue;
						auto at = grid.luxels[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x)];
						int distance = (x - luxel.x) * (x - luxel.x) + (y - luxel.y) * (y - luxel.y);
						if (at >= 0 && !buried_[static_cast<std::size_t>(at)] && distance < bestDistance)
						{
							best = at;
							bestDistance = distance;
						}
					}
				}
			}
			if (best < 0)
				return;
			const auto& from = luxels_[static_cast<std::size_t>(best)];
			auto& texels = pages[static_cast<std::size_t>(luxel.page)].texels;
			for (int m = 0; m < (luxel.bumped ? 4 : 1); ++m)
				texels[luxel.texel + static_cast<std::size_t>(m) * luxel.stride] = texels[from.texel + static_cast<std::size_t>(m) * from.stride];
		});
		if (stop)
			return std::nullopt;

		// the six faces of a cube at each probe: light from the sky, off the island and its glowing surfaces
		constexpr Vector3f Axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
		int probeRays = std::max(quality.bounceRays, 32);
		parallel(probes.size(), [&](std::size_t i) {
			auto at = Narrow(probes[i]);
			int cluster = ClusterAt(at);
			for (int face = 0; face < 6; ++face)
			{
				auto light = Direct(at, Axes[face], nullptr, sky, sampling, cluster, SkyTerm | SurfaceTerm)[0];
				light = Add(light, Bounce(at, Axes[face], bounced, probeRays, static_cast<float>(face)));
				// cube faces are linear, as the engine reads them
				relit.probes[i].faces[static_cast<std::size_t>(face)] = Scale(light, 1.0f / 255.0f);
			}
		});
		if (stop)
			return std::nullopt;
		return relit;
	}
}
