#include "gmx/world/relight.h"

#include "gmx/world/brush_faces.h"
#include "gmx/world/displacement_grid.h"
#include "gmx/world/model_lighting.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <map>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string_view>
#include <limits>
#include <numbers>
#include <tuple>
#include <thread>
#include <unordered_map>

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
		/// Pieces of work whose rays go to the GPU together
		constexpr std::size_t GpuGroup = 16384;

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
		constexpr int SurfedgesLump = 13;
		/// vrad's smoothing_threshold, cos 45 degrees, and SMOOTHING_GROUP_HARD_EDGE
		constexpr double SmoothingThreshold = 0.7071067;
		constexpr std::uint32_t HardEdge = 0x80000000u;
		constexpr std::size_t TexdataSize = 32;
		/// dtexdata_t's name string table index
		constexpr std::size_t TexdataName = 12;
		constexpr int TexdataStringDataLump = 43;
		constexpr int TexdataStringTableLump = 44;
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

		/// texdata's material, lower case
		std::string MaterialNameOf(const gmxbsp::Map& map, int texdata)
		{
			const auto& texdatas = map.stock[TexdataLump].data;
			const auto& table = map.stock[TexdataStringTableLump].data;
			const auto& names = map.stock[TexdataStringDataLump].data;
			auto at = static_cast<std::size_t>(texdata) * TexdataSize;
			if (texdata < 0 || at + TexdataSize > texdatas.size())
				return {};
			std::int32_t nameIndex = 0;
			std::memcpy(&nameIndex, texdatas.data() + at + TexdataName, sizeof(nameIndex));
			if (nameIndex < 0 || (static_cast<std::size_t>(nameIndex) + 1) * 4 > table.size())
				return {};
			std::int32_t offset = 0;
			std::memcpy(&offset, table.data() + static_cast<std::size_t>(nameIndex) * 4, sizeof(offset));
			if (offset < 0 || static_cast<std::size_t>(offset) >= names.size())
				return {};
			const auto* name = reinterpret_cast<const char*>(names.data()) + offset;
			std::string out(name, strnlen(name, names.size() - static_cast<std::size_t>(offset)));
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		/// The texdata named material's, or 0.25 without one
		Vector3f ReflectivityNamed(const gmxbsp::Map& map, std::string_view material)
		{
			const auto& texdata = map.stock[TexdataLump].data;
			const auto& table = map.stock[TexdataStringTableLump].data;
			const auto& names = map.stock[TexdataStringDataLump].data;
			for (std::size_t at = 0; at + TexdataSize <= texdata.size(); at += TexdataSize)
			{
				std::int32_t nameIndex = 0;
				std::memcpy(&nameIndex, texdata.data() + at + TexdataName, sizeof(nameIndex));
				if (nameIndex < 0 || (static_cast<std::size_t>(nameIndex) + 1) * 4 > table.size())
					continue;
				std::int32_t offset = 0;
				std::memcpy(&offset, table.data() + static_cast<std::size_t>(nameIndex) * 4, sizeof(offset));
				if (offset < 0 || static_cast<std::size_t>(offset) >= names.size())
					continue;
				const auto* name = reinterpret_cast<const char*>(names.data()) + offset;
				auto length = strnlen(name, names.size() - static_cast<std::size_t>(offset));
				if (length != material.size() ||
					!std::equal(material.begin(), material.end(), name, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) ==
						std::tolower(static_cast<unsigned char>(b)); }))
					continue;
				Vector3f r;
				std::memcpy(&r, texdata.data() + at, sizeof(r));
				return r;
			}
			return {0.25f, 0.25f, 0.25f};
		}

		/// Barycentric weights of the point of triangle a, b, c nearest p (Ericson's closest point on a triangle)
		std::array<double, 3> NearestOnTriangle(const math::Vector3d& p, const math::Vector3d& a, const math::Vector3d& b, const math::Vector3d& c)
		{
			auto ab = b - a;
			auto ac = c - a;
			auto ap = p - a;
			double d1 = math::Dot(ab, ap);
			double d2 = math::Dot(ac, ap);
			if (d1 <= 0.0 && d2 <= 0.0)
				return {1.0, 0.0, 0.0};
			auto bp = p - b;
			double d3 = math::Dot(ab, bp);
			double d4 = math::Dot(ac, bp);
			if (d3 >= 0.0 && d4 <= d3)
				return {0.0, 1.0, 0.0};
			double vc = d1 * d4 - d3 * d2;
			if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
			{
				double v = d1 / (d1 - d3);
				return {1.0 - v, v, 0.0};
			}
			auto cp = p - c;
			double d5 = math::Dot(ab, cp);
			double d6 = math::Dot(ac, cp);
			if (d6 >= 0.0 && d5 <= d6)
				return {0.0, 0.0, 1.0};
			double vb = d5 * d2 - d1 * d6;
			if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
			{
				double w = d2 / (d2 - d6);
				return {1.0 - w, 0.0, w};
			}
			double va = d3 * d6 - d5 * d4;
			if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
			{
				double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
				return {0.0, 1.0 - w, w};
			}
			double denominator = 1.0 / (va + vb + vc);
			double v = vb * denominator;
			double w = vc * denominator;
			return {1.0 - v - w, v, w};
		}

		struct LuxelPoint
		{
			double s = 0.0;
			double t = 0.0;
		};

		/// vrad's ClipWindingEpsilon on the line where axis (0 s, 1 t) is at: below it, then above. Points within its
		/// lightmap epsilon of the line are on it
		void SplitAt(const std::vector<LuxelPoint>& in, int axis, double at, std::vector<LuxelPoint>& below, std::vector<LuxelPoint>& above)
		{
			constexpr double Epsilon = 0.1 / 16.0;
			enum Side { Front, Back, On };
			below.clear();
			above.clear();
			std::vector<double> dists(in.size());
			std::vector<Side> sides(in.size());
			bool front = false, back = false;
			for (std::size_t i = 0; i < in.size(); ++i)
			{
				dists[i] = (axis == 0 ? in[i].s : in[i].t) - at;
				sides[i] = dists[i] > Epsilon ? Front : dists[i] < -Epsilon ? Back : On;
				front |= sides[i] == Front;
				back |= sides[i] == Back;
			}
			if (!front)
			{
				below = in;
				return;
			}
			if (!back)
			{
				above = in;
				return;
			}
			for (std::size_t i = 0; i < in.size(); ++i)
			{
				const auto& p = in[i];
				if (sides[i] == On)
				{
					below.push_back(p);
					above.push_back(p);
					continue;
				}
				(sides[i] == Front ? above : below).push_back(p);
				auto next = (i + 1) % in.size();
				if (sides[next] == On || sides[next] == sides[i])
					continue;
				const auto& q = in[next];
				double f = dists[i] / (dists[i] - dists[next]);
				LuxelPoint middle = axis == 0 ? LuxelPoint{at, p.t + f * (q.t - p.t)} : LuxelPoint{p.s + f * (q.s - p.s), at};
				below.push_back(middle);
				above.push_back(middle);
			}
		}

		/// GModWindingAreaAndBalancePoint's point: the middle of a polygon by area
		LuxelPoint BalancePoint(const std::vector<LuxelPoint>& polygon)
		{
			LuxelPoint sum;
			double total = 0.0;
			for (std::size_t i = 2; i < polygon.size(); ++i)
			{
				const auto& a = polygon[0];
				const auto& b = polygon[i - 1];
				const auto& c = polygon[i];
				double area = (b.s - a.s) * (c.t - a.t) - (b.t - a.t) * (c.s - a.s);
				total += area;
				sum.s += area * (a.s + b.s + c.s) / 3.0;
				sum.t += area * (a.t + b.t + c.t) / 3.0;
			}
			if (total == 0.0)
				return polygon.empty() ? LuxelPoint{} : polygon[0];
			return {sum.s / total, sum.t / total};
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

	RelightScene::Occluders RelightScene::OccludersOf(const gmxbsp::Map& map, std::initializer_list<const TriangleMesh*> meshes)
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
			auto indices = DisplacementTriangles(grid->size);
			for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				for (std::size_t m = 0; m < 3; ++m)
					out.corners.push_back(Narrow(grid->positions[static_cast<std::size_t>(indices[t + m])]));
				out.reflectivity.push_back(reflectivity);
			}
		}
		for (const auto* triangles : meshes)
		{
			if (!triangles)
				continue;
			std::vector<Vector3f> reflectivities;
			for (const auto& material : triangles->materials)
				reflectivities.push_back(ReflectivityNamed(map, material));
			for (const auto& triangle : triangles->triangles)
			{
				for (auto corner : triangle.vertices)
					out.corners.push_back(Narrow(triangles->vertices[corner].position));
				out.reflectivity.push_back(reflectivities[triangle.material]);
			}
		}
		return out;
	}

	RelightScene::Occluders RelightScene::Split(Occluders occluders)
	{
		constexpr float LongestEdge = 1024.0f;
		Occluders out;
		std::vector<std::array<Vector3f, 3>> pending;
		for (std::size_t t = 0; t < occluders.reflectivity.size(); ++t)
		{
			if (t == occluders.propsFrom)
				out.propsFrom = out.reflectivity.size();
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

	std::shared_ptr<RelightScene> RelightScene::Of(const gmxbsp::Map& map, const TriangleMesh& solid, const TriangleMesh* props)
	{
		Occluders occluders;
		std::vector<Vector3f> reflectivities;
		for (const auto& material : solid.materials)
			reflectivities.push_back(ReflectivityNamed(map, material));
		for (const auto& triangle : solid.triangles)
		{
			for (auto corner : triangle.vertices)
				occluders.corners.push_back(Narrow(solid.vertices[corner].position));
			occluders.reflectivity.push_back(reflectivities[triangle.material]);
		}
		return std::shared_ptr<RelightScene>(new RelightScene(Split(WithProps(std::move(occluders), map, props)), {}));
	}

	RelightScene::RelightScene(Occluders occluders, const std::function<int(const Vector3f&)>& clusterAt)
		: reflectivity(std::move(occluders.reflectivity)), lamps(static_cast<bool>(clusterAt))
	{
		auto solidCount = std::min(occluders.propsFrom, occluders.corners.size() / 3);
		corners.assign(occluders.corners.begin(), occluders.corners.begin() + static_cast<std::ptrdiff_t>(solidCount * 3));
		corners.insert(corners.end(), occluders.sky.begin(), occluders.sky.end());
		corners.insert(corners.end(), occluders.corners.begin() + static_cast<std::ptrdiff_t>(solidCount * 3), occluders.corners.end());
		solid = static_cast<std::uint32_t>(solidCount);
		propsAt = static_cast<std::uint32_t>(solidCount + occluders.sky.size() / 3);
		for (std::size_t i = 0; i + 2 < occluders.corners.size(); i += 3)
		{
			const auto& a = occluders.corners[i];
			const auto& b = occluders.corners[i + 1];
			const auto& c = occluders.corners[i + 2];
			// clockwise from their front
			normals.push_back(Normalized(Cross(Sub(c, a), Sub(b, a))));
			centres.push_back(Scale(Add(Add(a, b), c), 1.0f / 3.0f));
			// props' light is found without rays
			clusters.push_back(clusterAt && i / 3 < solidCount ? clusterAt(Add(centres.back(), Scale(normals.back(), Lift))) : -1);
		}
	}

	const RayScene& RelightScene::Embree() const
	{
		std::call_once(embreeOnce_, [&] {
			std::span<const Vector3f> all(corners);
			std::vector<Vector3f> blocking(all.begin(), all.begin() + solid * 3);
			blocking.insert(blocking.end(), all.begin() + propsAt * 3, all.end());
			embree_.emplace(blocking, solid);
			embreeSky_.emplace(all.subspan(solid * 3, (propsAt - solid) * 3));
		});
		return *embree_;
	}

	const RayScene& RelightScene::EmbreeSky() const
	{
		Embree();
		return *embreeSky_;
	}

	const gpu::RayTracer* RelightScene::Gpu() const
	{
		std::call_once(gpuOnce_, [&] {
			if (gpu::RayTracingAvailable())
				gpu_ = gpu::RayTracer::Make(corners, propsAt, solid);
		});
		return gpu_.get();
	}

	std::shared_ptr<const std::vector<Vector3f>> RelightScene::Bounced(const SkyLight& sky,
		const std::function<std::optional<std::vector<Vector3f>>()>& make) const
	{
		std::scoped_lock lock(bouncedMutex_);
		auto same = [&](const SkyLight& other) {
			return other.direction == sky.direction && other.sun == sky.sun && other.ambient == sky.ambient && other.sunSpread == sky.sunSpread;
		};
		if (!bounced_ || !bouncedSky_ || !same(*bouncedSky_))
		{
			auto made = make();
			if (!made)
				return nullptr;
			bounced_ = std::make_shared<const std::vector<Vector3f>>(std::move(*made));
			bouncedSky_ = sky;
		}
		return bounced_;
	}

	BspInsertRelighter::BspInsertRelighter(const gmxbsp::Map& map, const BspInsertMesh& mesh, bool hdr, const TriangleMesh* triangles,
		const TriangleMesh* surroundings, const TriangleMesh* props)
		: BspInsertRelighter(map, mesh, hdr, triangles, surroundings, {}, {})
	{
		scene_ = std::shared_ptr<const RelightScene>(new RelightScene(
			RelightScene::Split(RelightScene::WithProps(RelightScene::OccludersOf(map, {triangles, surroundings}), map, props)),
			[&](const Vector3f& point) { return ClusterAt(point); }));
	}

	BspInsertRelighter::BspInsertRelighter(const gmxbsp::Map& map, const BspInsertMesh& mesh, bool hdr, const TriangleMesh* triangles,
		std::shared_ptr<const RelightScene> scene, const math::Vector3d& offset, const TriangleMesh* around,
		std::pair<std::size_t, std::size_t> skip)
		: BspInsertRelighter(map, mesh, hdr, triangles, around, offset, skip)
	{
		scene_ = std::move(scene);
		offset_ = Narrow(offset);
		for (auto& luxel : luxels_)
			luxel.position = Add(luxel.position, offset_);
		for (auto& light : lights_)
			light.origin = Add(light.origin, offset_);
	}

	RelightScene::Occluders RelightScene::WithProps(Occluders occluders, const gmxbsp::Map& map, const TriangleMesh* props)
	{
		if (!props || props->Empty())
			return occluders;
		occluders.propsFrom = occluders.reflectivity.size();
		std::vector<Vector3f> reflectivities;
		for (const auto& material : props->materials)
			reflectivities.push_back(ReflectivityNamed(map, material));
		for (const auto& triangle : props->triangles)
		{
			for (auto corner : triangle.vertices)
				occluders.corners.push_back(Narrow(props->vertices[corner].position));
			occluders.reflectivity.push_back(reflectivities[triangle.material]);
		}
		return occluders;
	}

	BspInsertRelighter::BspInsertRelighter(const gmxbsp::Map& map, const BspInsertMesh& mesh, bool hdr, const TriangleMesh* triangles,
		const TriangleMesh* around, const math::Vector3d& aroundOrigin, std::pair<std::size_t, std::size_t> skip)
		: visibility_(ModelLighting::FromMap(map, hdr))
	{
		for (const auto& page : mesh.pages)
			pages_.push_back({page.width, page.height, {}, page.bumped});

		const auto& worldLights = hdr && !map.worldLightsHdr.empty() ? map.worldLightsHdr : map.worldLights;
		for (const auto& w : worldLights)
		{
			// the BSP-insert's sun and sky are the world's. Switchable lights are lit, as they start in game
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

		std::unordered_map<std::string, std::uint32_t> materialIndex;
		auto materialOf = [&](std::string name) {
			auto [at, added] = materialIndex.try_emplace(name, static_cast<std::uint32_t>(materials_.size()));
			if (added)
				materials_.push_back(std::move(name));
			return at->second;
		};

		std::vector<std::int32_t> gridOfFace(map.faces.size(), -1);
		for (const auto& lightmap : mesh.lightmaps)
		{
			const auto& face = map.faces[lightmap.face];
			const auto& texinfo = map.texinfo[face.texinfo];
			auto material = materialOf(MaterialNameOf(map, texinfo.texdata));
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
			Grid layout;
			layout.width = lightmap.width;
			layout.height = lightmap.height;
			layout.luxels.assign(static_cast<std::size_t>(lightmap.width) * static_cast<std::size_t>(lightmap.height), -1);
			layout.page = lightmap.page;
			layout.texel = static_cast<std::size_t>(lightmap.y) * pageWidth + static_cast<std::size_t>(lightmap.x);
			layout.pageWidth = pageWidth;
			layout.bumped = lightmap.bumped;
			layout.displacement = grid.has_value();
			// luxel space, from the face's lightmap mins
			math::Vector3d n[3] = {{texinfo.lightmapVecs[0][0], texinfo.lightmapVecs[0][1], texinfo.lightmapVecs[0][2]},
				{texinfo.lightmapVecs[1][0], texinfo.lightmapVecs[1][1], texinfo.lightmapVecs[1][2]}, flat};
			for (int k = 0; k < 2; ++k)
			{
				layout.axes[k] = n[k];
				layout.offsets[k] = texinfo.lightmapVecs[k][3] - static_cast<double>(face.lightmapMins[k]);
			}
			double atOrigin[3] = {-layout.offsets[0], -layout.offsets[1], plane.dist};
			double alongS[3] = {1.0, 0.0, 0.0};
			double alongT[3] = {0.0, 1.0, 0.0};
			auto origin = Solve(n, atOrigin);
			auto u = Solve(n, alongS);
			auto v = Solve(n, alongT);
			if (!origin || !u || !v)
				continue;
			layout.origin = *origin;
			layout.u = *u;
			layout.v = *v;
			luxelCount_ += layout.luxels.size();
			grids_.push_back(std::move(layout));
			auto& placed = grids_.back();
			auto gridIndex = static_cast<std::uint32_t>(grids_.size() - 1);
			gridOfFace[lightmap.face] = static_cast<std::int32_t>(gridIndex);

			auto add = [&](Luxel luxel, int x, int y) {
				luxel.grid = gridIndex;
				luxel.x = static_cast<std::uint16_t>(x);
				luxel.y = static_cast<std::uint16_t>(y);
				luxel.material = material;
				luxel.bumped = lightmap.bumped;
				if (luxel.bumped)
					luxel.bump = BumpNormals(s, t, Narrow(flat), luxel.normal);
				luxel.cluster = ClusterAt(Add(luxel.position, Scale(luxel.normal, Lift)));
				placed.luxels[static_cast<std::size_t>(y) * static_cast<std::size_t>(placed.width) + static_cast<std::size_t>(x)] =
					static_cast<std::int32_t>(luxels_.size());
				luxels_.push_back(luxel);
			};

			if (!grid)
			{
				// BuildFacesamples: the face in luxel space cut a row, then a square, at a time, a sample in the middle of
				// each piece
				std::vector<LuxelPoint> rest;
				for (const auto& p : polygon)
					rest.push_back({math::Dot(placed.axes[0], p) + placed.offsets[0], math::Dot(placed.axes[1], p) + placed.offsets[1]});
				for (int y = 0; y < lightmap.height && !rest.empty(); ++y)
				{
					std::vector<LuxelPoint> row, after;
					SplitAt(rest, 1, y + 1.0, row, after);
					for (int x = 0; x < lightmap.width && !row.empty(); ++x)
					{
						std::vector<LuxelPoint> square, along;
						SplitAt(row, 0, x + 1.0, square, along);
						if (!square.empty())
						{
							Luxel luxel;
							auto middle = BalancePoint(square);
							luxel.s = static_cast<float>(middle.s);
							luxel.t = static_cast<float>(middle.t);
							luxel.mins = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
							luxel.maxs = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
							for (const auto& p : square)
							{
								luxel.mins = {std::min(luxel.mins[0], static_cast<float>(p.s)), std::min(luxel.mins[1], static_cast<float>(p.t))};
								luxel.maxs = {std::max(luxel.maxs[0], static_cast<float>(p.s)), std::max(luxel.maxs[1], static_cast<float>(p.t))};
							}
							auto position = placed.origin + placed.u * middle.s + placed.v * middle.t;
							luxel.position = Narrow(position);
							luxel.normal = PhongNormal(position, polygon, cornerNormals, Narrow(flat));
							add(luxel, x, y);
						}
						row = std::move(along);
					}
					rest = std::move(after);
				}
				continue;
			}

			for (int y = 0; y < lightmap.height; ++y)
			{
				for (int x = 0; x < lightmap.width; ++x)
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
					Luxel luxel;
					luxel.normal = Normalized(Narrow(normal));
					// the blend can be under the grid's triangles where it bends: out of them, or it shades itself
					luxel.position = Add(Narrow(position), Scale(luxel.normal, DisplacementLift));
					add(luxel, x, y);
				}
			}
		}

		// the mesh's charts: each luxel at the nearest point of the chart's triangles, if one's within a luxel of its middle
		if (triangles)
		{
			auto normals = VertexNormals(*triangles, around, aroundOrigin, skip);
			for (const auto& chart : mesh.charts)
			{
				auto pageWidth = static_cast<std::size_t>(mesh.pages[static_cast<std::size_t>(chart.page)].width);
				Grid layout;
				layout.width = chart.width;
				layout.height = chart.height;
				layout.luxels.assign(static_cast<std::size_t>(chart.width) * static_cast<std::size_t>(chart.height), -1);
				layout.page = chart.page;
				layout.texel = static_cast<std::size_t>(chart.y) * pageWidth + static_cast<std::size_t>(chart.x);
				layout.pageWidth = pageWidth;
				layout.displacement = true;
				layout.mesh = true;
				layout.axes = chart.axes;
				layout.offsets = chart.offsets;
				luxelCount_ += layout.luxels.size();
				grids_.push_back(std::move(layout));
				auto gridIndex = static_cast<std::uint32_t>(grids_.size() - 1);

				std::vector<double> nearest(static_cast<std::size_t>(chart.width) * static_cast<std::size_t>(chart.height), 1.0);
				std::vector<std::pair<math::Vector3d, math::Vector3d>> at(nearest.size());
				std::vector<std::uint32_t> nearestTriangle(nearest.size(), 0);
				for (auto t : chart.triangles)
				{
					const auto& corners = triangles->triangles[t].vertices;
					std::array<math::Vector3d, 3> points;
					std::array<math::Vector3d, 3> flat;
					for (std::size_t k = 0; k < 3; ++k)
					{
						points[k] = triangles->vertices[corners[k]].position;
						flat[k] = {math::Dot(chart.axes[0], points[k]) + chart.offsets[0], math::Dot(chart.axes[1], points[k]) + chart.offsets[1], 0.0};
					}
					auto lowX = std::max(static_cast<int>(std::floor(std::min({flat[0].x, flat[1].x, flat[2].x}))) - 1, 0);
					auto lowY = std::max(static_cast<int>(std::floor(std::min({flat[0].y, flat[1].y, flat[2].y}))) - 1, 0);
					auto highX = std::min(static_cast<int>(std::ceil(std::max({flat[0].x, flat[1].x, flat[2].x}))) + 1, chart.width - 1);
					auto highY = std::min(static_cast<int>(std::ceil(std::max({flat[0].y, flat[1].y, flat[2].y}))) + 1, chart.height - 1);
					for (int y = lowY; y <= highY; ++y)
					{
						for (int x = lowX; x <= highX; ++x)
						{
							math::Vector3d middle{x + 0.5, y + 0.5, 0.0};
							auto weights = NearestOnTriangle(middle, flat[0], flat[1], flat[2]);
							auto onFlat = flat[0] * weights[0] + flat[1] * weights[1] + flat[2] * weights[2];
							double distance = math::Length(onFlat - middle);
							auto square = static_cast<std::size_t>(y) * static_cast<std::size_t>(chart.width) + static_cast<std::size_t>(x);
							if (distance >= nearest[square])
								continue;
							nearest[square] = distance;
							nearestTriangle[square] = t;
							auto normal =normals[corners[0]] * weights[0] + normals[corners[1]] * weights[1] + normals[corners[2]] * weights[2];
							at[square] = {points[0] * weights[0] + points[1] * weights[1] + points[2] * weights[2], normal};
						}
					}
				}
				auto& placed = grids_[gridIndex];
				for (int y = 0; y < chart.height; ++y)
				{
					for (int x = 0; x < chart.width; ++x)
					{
						auto square = static_cast<std::size_t>(y) * static_cast<std::size_t>(chart.width) + static_cast<std::size_t>(x);
						if (nearest[square] >= 1.0)
							continue;
						Luxel luxel;
						luxel.normal = Normalized(Narrow(at[square].second));
						luxel.position = Add(Narrow(at[square].first), Scale(luxel.normal, DisplacementLift));
						luxel.grid = gridIndex;
						luxel.x = static_cast<std::uint16_t>(x);
						luxel.y = static_cast<std::uint16_t>(y);
						auto triangleMaterial = triangles->triangles[nearestTriangle[square]].material;
						auto name = triangleMaterial < triangles->materials.size() ? triangles->materials[triangleMaterial] : std::string();
						std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						luxel.material = materialOf(std::move(name));
						luxel.cluster = ClusterAt(Add(luxel.position, Scale(luxel.normal, Lift)));
						placed.luxels[square] = static_cast<std::int32_t>(luxels_.size());
						luxels_.push_back(luxel);
					}
				}
			}
		}

		// PairEdges: faces sharing a corner, both flat, within 45 degrees or in a smoothing group together
		std::unordered_map<std::int32_t, std::vector<std::uint32_t>> facesAt;
		auto cornersOf = [&](const gmxbsp::Face& face) {
			std::vector<std::int32_t> corners;
			const auto& surfedges = map.stock[SurfedgesLump].data;
			for (int e = 0; e < face.numedges; ++e)
			{
				auto at = (static_cast<std::size_t>(face.firstedge) + static_cast<std::size_t>(e)) * sizeof(std::int32_t);
				if (at + sizeof(std::int32_t) > surfedges.size())
					break;
				std::int32_t surfedge;
				std::memcpy(&surfedge, surfedges.data() + at, sizeof(surfedge));
				auto edge = static_cast<std::size_t>(std::abs(surfedge));
				if (edge < map.edges.size())
					corners.push_back(map.edges[edge].v[surfedge < 0 ? 1 : 0]);
			}
			return corners;
		};
		for (std::size_t f = 0; f < gridOfFace.size(); ++f)
		{
			if (gridOfFace[f] < 0 || grids_[static_cast<std::size_t>(gridOfFace[f])].displacement)
				continue;
			for (auto corner : cornersOf(map.faces[f]))
				facesAt[corner].push_back(static_cast<std::uint32_t>(f));
		}
		for (auto& [corner, faces] : facesAt)
		{
			for (auto a : faces)
			{
				const auto& faceA = map.faces[a];
				const auto& normalA = map.planes[faceA.planenum].normal;
				auto& neighbours = grids_[static_cast<std::size_t>(gridOfFace[a])].neighbours;
				for (auto b : faces)
				{
					if (a == b)
						continue;
					const auto& faceB = map.faces[b];
					const auto& normalB = map.planes[faceB.planenum].normal;
					if (faceA.smoothingGroups == 0 && faceB.smoothingGroups == 0)
					{
						if (normalA[0] * normalB[0] + normalA[1] * normalB[1] + normalA[2] * normalB[2] < SmoothingThreshold)
							continue;
					}
					else
					{
						auto shared = faceA.smoothingGroups & faceB.smoothingGroups;
						if (shared == 0 || (shared & HardEdge) != 0)
							continue;
					}
					auto grid = static_cast<std::uint32_t>(gridOfFace[b]);
					if (std::find(neighbours.begin(), neighbours.end(), grid) == neighbours.end())
						neighbours.push_back(grid);
				}
			}
		}
	}

	BspInsertRelighter::~BspInsertRelighter() = default;

	void BspInsertRelighter::UseGpu(bool use, float share)
	{
		gpuShare_ = share;
		gpu_ = use ? scene_->Gpu() : nullptr;
	}

	void BspInsertRelighter::KeepSun(const std::function<bool(std::string_view material)>& keeps)
	{
		std::vector<std::uint8_t> kept(materials_.size());
		bool any = false;
		for (std::size_t m = 0; m < materials_.size(); ++m)
		{
			kept[m] = keeps(materials_[m]) ? 1 : 0;
			any = any || kept[m];
		}
		sunKept_.clear();
		for (auto& grid : grids_)
			grid.sunKept = false;
		if (!any)
			return;
		sunKept_.resize(luxels_.size());
		for (std::size_t i = 0; i < luxels_.size(); ++i)
		{
			sunKept_[i] = kept[luxels_[i].material];
			auto& grid = grids_[luxels_[i].grid];
			if (!grid.mesh && sunKept_[i])
				grid.sunKept = true;
		}
	}

	class BspInsertRelighter::Rays
	{
	public:
		explicit Rays(std::vector<gpu::Ray>* noted) : noted_(noted) {}
		explicit Rays(std::span<const gpu::Hit> answers) : answers_(answers) {}

		gpu::Hit Ask(const Vector3f& origin, const Vector3f& direction, float maxDistance, bool props)
		{
			if (noted_)
			{
				noted_->push_back({origin, maxDistance, direction, props ? 1u : 0u});
				return {maxDistance, gpu::NoHit};
			}
			return next_ < answers_.size() ? answers_[next_++] : gpu::Hit{maxDistance, gpu::NoHit};
		}

	private:
		std::vector<gpu::Ray>* noted_ = nullptr;
		std::span<const gpu::Hit> answers_;
		std::size_t next_ = 0;
	};

	bool BspInsertRelighter::SkyBlocked(Rays* rays, const Vector3f& origin, const Vector3f& direction, float maxDistance, bool props) const
	{
		if (!rays)
			return BlocksSky(origin, direction, maxDistance, props);
		auto hit = rays->Ask(origin, direction, maxDistance, props);
		return hit.triangle != gpu::NoHit && (hit.triangle < scene_->solid || hit.triangle >= scene_->propsAt);
	}

	bool BspInsertRelighter::Blocked(Rays* rays, const Vector3f& origin, const Vector3f& direction, float maxDistance) const
	{
		if (!rays)
			return Scene().Occluded(origin, direction, maxDistance);
		auto hit = rays->Ask(origin, direction, maxDistance, true);
		return hit.triangle != gpu::NoHit && (hit.triangle < scene_->solid || hit.triangle >= scene_->propsAt);
	}

	std::optional<std::uint32_t> BspInsertRelighter::FirstHit(Rays* rays, const Vector3f& origin, const Vector3f& direction, float maxDistance) const
	{
		if (!rays)
		{
			float reach = maxDistance;
			if (auto shell = SkyScene().Closest(origin, direction, maxDistance))
				reach = shell->distance;
			auto hit = Scene().Closest(origin, direction, reach);
			return hit ? std::optional(hit->triangle) : std::nullopt;
		}
		auto hit = rays->Ask(origin, direction, maxDistance, true);
		if (hit.triangle == gpu::NoHit || (hit.triangle >= scene_->solid && hit.triangle < scene_->propsAt))
			return std::nullopt;
		return hit.triangle < scene_->solid ? hit.triangle : hit.triangle - (scene_->propsAt - scene_->solid);
	}

	int BspInsertRelighter::ClusterAt(const Vector3f& point) const
	{
		return visibility_.ClusterOf(visibility_.LeafAt({point.x, point.y, point.z}));
	}

	bool BspInsertRelighter::Buried(const Luxel& luxel, Rays* rays) const
	{
		Vector3f tangent = Normalized(std::abs(luxel.normal.z) < 0.9f ? Cross(luxel.normal, {0, 0, 1}) : Cross(luxel.normal, {1, 0, 0}));
		Vector3f bitangent = Cross(luxel.normal, tangent);
		auto origin = Add(luxel.position, Scale(luxel.normal, Lift));
		const Vector3f directions[] = {luxel.normal, Normalized(Add(luxel.normal, tangent)), Normalized(Sub(luxel.normal, tangent)),
			Normalized(Add(luxel.normal, bitangent)), Normalized(Sub(luxel.normal, bitangent))};
		int inside = 0;
		for (const auto& direction : directions)
		{
			auto hit = FirstHit(rays, origin, direction, BuriedReach);
			if (hit && Dot(scene_->normals[*hit], direction) > 0.0f)
				++inside;
		}
		return inside * 2 > static_cast<int>(std::size(directions));
	}

	bool BspInsertRelighter::BlocksSky(const Vector3f& origin, const Vector3f& direction, float maxDistance, bool props) const
	{
		if (auto shell = SkyScene().Closest(origin, direction, maxDistance))
			maxDistance = shell->distance;
		return Scene().Occluded(origin, direction, maxDistance, props);
	}

	bool BspInsertRelighter::Reaches(const ModelLighting& lighting, const Vector3f& sunDirection, int light, const math::Vector3d& point) const
	{
		// the engine's light cache: the sky from the point, a light from the point to 8 units short of it
		constexpr float Slack = 8.0f;
		auto here = Narrow(point);
		auto origin = Add(here, offset_);
		if (light == SunLight)
			return !BlocksSky(origin, Scale(sunDirection, -1.0f), Far, false);
		const auto& lights = lighting.Lights();
		if (light < 0 || static_cast<std::size_t>(light) >= lights.size())
			return false;
		auto toLight = Sub(Narrow(lights[static_cast<std::size_t>(light)].origin), here);
		float distance = std::sqrt(Dot(toLight, toLight));
		if (distance <= Slack)
			return true;
		return !Scene().Occluded(origin, Scale(toLight, 1.0f / distance), distance - Slack, false);
	}

	std::vector<std::uint8_t> BspInsertRelighter::Reaches(const ModelLighting& lighting, const Vector3f& sunDirection,
		std::span<const std::pair<int, math::Vector3d>> asks) const
	{
		std::vector<std::uint8_t> out(asks.size(), 0);
		if (!gpu_)
		{
			for (std::size_t i = 0; i < asks.size(); ++i)
				out[i] = Reaches(lighting, sunDirection, asks[i].first, asks[i].second) ? 1 : 0;
			return out;
		}
		constexpr float Slack = 8.0f;
		const auto& lights = lighting.Lights();
		std::vector<gpu::Ray> rays;
		std::vector<std::size_t> traced;
		for (std::size_t i = 0; i < asks.size(); ++i)
		{
			auto [light, point] = asks[i];
			auto here = Narrow(point);
			auto origin = Add(here, offset_);
			if (light == SunLight)
			{
				rays.push_back({origin, Far, Scale(sunDirection, -1.0f), 0});
				traced.push_back(i);
				continue;
			}
			if (light < 0 || static_cast<std::size_t>(light) >= lights.size())
				continue;
			auto toLight = Sub(Narrow(lights[static_cast<std::size_t>(light)].origin), here);
			float distance = std::sqrt(Dot(toLight, toLight));
			if (distance <= Slack)
			{
				out[i] = 1;
				continue;
			}
			rays.push_back({origin, distance - Slack, Scale(toLight, 1.0f / distance), 0});
			traced.push_back(i);
		}
		std::vector<gpu::Hit> hits(rays.size());
		if (!gpu_->Closest(rays, hits))
		{
			for (auto i : traced)
				out[i] = Reaches(lighting, sunDirection, asks[i].first, asks[i].second) ? 1 : 0;
			return out;
		}
		// the sky shell lets the light through
		for (std::size_t k = 0; k < traced.size(); ++k)
			out[traced[k]] = hits[k].triangle == gpu::NoHit || hits[k].triangle >= scene_->solid ? 1 : 0;
		return out;
	}

	std::array<Vector3f, 4> BspInsertRelighter::Direct(const Vector3f& position, const Vector3f& normal,
		const std::array<Vector3f, 3>* bump, const SkyLight& sky, const Sampling& sampling, int cluster, unsigned terms, Rays* rays) const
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
				return direction.z > 0.0f && !SkyBlocked(rays, origin, direction, Far) ? 1.0f : 0.0f;
			};
			// the rest only where the first few disagree: the shadow's soft edge. All of them on the GPU
			int first = rays ? samples : std::min(samples, FirstSunRays);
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
				// past the BSP-insert going down is the world's ground, not sky
				if (direction.z <= 0.0f)
					return;
				bool open = guess == Guess::Open;
				if (guess == Guess::Trace)
				{
					open = !SkyBlocked(rays, origin, direction, Far);
					(open ? anyOpen : anyBlocked) = true;
				}
				if (open)
				{
					for (int i = 0; i < 4; ++i)
						seen[i] += dots[i];
				}
			};
			// every few directions first: where they all agree, the rest are taken to agree too
			std::size_t stride = dome.size() >= AdaptiveSkyRays && !rays ? SkyStride : 1;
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

		// the BSP-insert's lights: GatherSampleStandardLightSSE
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
			if (reach > 0.0f && Blocked(rays, origin, Scale(toSource, 1.0f / reach), reach - Lift))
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

	Vector3f BspInsertRelighter::Bounce(const Vector3f& position, const Vector3f& normal, const std::vector<Vector3f>& bounced, int count,
		float spin, Rays* rays) const
	{
		Vector3f tangent = Normalized(std::abs(normal.z) < 0.9f ? Cross(normal, {0, 0, 1}) : Cross(normal, {1, 0, 0}));
		Vector3f bitangent = Cross(normal, tangent);
		auto origin = Add(position, Scale(normal, Lift));
		Vector3f sum{};
		for (int k = 0; k < count; ++k)
		{
			float u = (static_cast<float>(k) + 0.5f) / static_cast<float>(count);
			float r = std::sqrt(u);
			float a = static_cast<float>(k) * 2.39996323f + spin;
			auto direction = Add(Add(Scale(tangent, r * std::cos(a)), Scale(bitangent, r * std::sin(a))),
				Scale(normal, std::sqrt(std::max(0.0f, 1.0f - u))));
			auto hit = FirstHit(rays, origin, direction, Far);
			if (!hit || Dot(scene_->normals[*hit], direction) >= 0.0f)
				continue;
			sum = Add(sum, bounced[*hit]);
		}
		return Scale(sum, 1.0f / static_cast<float>(std::max(count, 1)));
	}

	std::optional<RelitBspInsert> BspInsertRelighter::Light(const SkyLight& sky, const RelightQuality& quality, int threads,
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

		// on the GPU: a group's rays noted, traced together, then answered in the same order. Each piece of work runs twice
		// and has to ask for the same rays both times
		auto traced = [&](std::size_t count, auto&& work) {
			if (!gpu_)
			{
				parallel(count, [&](std::size_t i) { work(i, nullptr); });
				return;
			}
			for (std::size_t from = 0; from < count && !stop; from += GpuGroup)
			{
				auto n = std::min(GpuGroup, count - from);
				std::vector<std::vector<gpu::Ray>> noted(n);
				parallel(n, [&](std::size_t j) {
					Rays rays(&noted[j]);
					work(from + j, &rays);
				});
				std::vector<std::size_t> offsets(n + 1, 0);
				for (std::size_t j = 0; j < n; ++j)
					offsets[j + 1] = offsets[j] + noted[j].size();
				std::vector<gpu::Ray> all;
				all.reserve(offsets[n]);
				for (auto& each : noted)
				{
					all.insert(all.end(), each.begin(), each.end());
					std::vector<gpu::Ray>().swap(each);
				}
				std::vector<gpu::Hit> hits(all.size());
				if (!gpu_->Closest(all, hits))
				{
					// the device is gone: the rest on the CPU
					parallel(count - from, [&](std::size_t j) { work(from + j, nullptr); });
					return;
				}
				parallel(n, [&](std::size_t j) {
					Rays rays(std::span<const gpu::Hit>(hits).subspan(offsets[j], offsets[j + 1] - offsets[j]));
					work(from + j, &rays);
				});
			}
		};

		// on the GPU, a pass's points lit in one go: point i at position, facing normal, with bump normals or none, in a cluster
		static const auto jitter = SpherePoints(30);
		std::vector<gpu::ShadeLamp> lamps;
		for (const auto& light : lights_)
		{
			lamps.push_back({light.origin, light.type, light.intensity, light.stopdot, light.normal, light.stopdot2, light.exponent,
				light.constantAttn, light.linearAttn, light.quadraticAttn});
		}
		auto shaded = [&](std::size_t count, auto&& pointOf, std::uint32_t terms, const Sampling& with, int bounceRays,
						  std::span<const Vector3f> bouncedOnGpu, std::vector<gpu::ShadeLight>* soft = nullptr)
			-> std::optional<std::vector<gpu::ShadeLight>> {
			std::vector<gpu::ShadePoint> points(count);
			std::map<int, std::uint32_t> rows;
			for (std::size_t i = 0; i < count; ++i)
			{
				int cluster = 0;
				pointOf(i, points[i], cluster);
				points[i].row = rows.try_emplace(cluster, static_cast<std::uint32_t>(rows.size())).first->second;
			}
			std::vector<std::uint8_t> sees(rows.size() * lights_.size());
			for (const auto& [cluster, row] : rows)
			{
				for (std::size_t l = 0; l < lights_.size(); ++l)
					sees[row * lights_.size() + l] = visibility_.ClusterSees(cluster, lights_[l].cluster) ? 1 : 0;
			}
			gpu::ShadeSettings settings{(terms & SunTerm) ? Narrow(sky.sun) : Vector3f{}, static_cast<float>(sky.sunSpread),
				Scale(Narrow(sky.direction), -1.0f), static_cast<std::uint32_t>(std::max(1, with.sunRays)),
				(terms & SkyTerm) ? Narrow(sky.ambient) : Vector3f{}, terms, static_cast<std::uint32_t>(std::max(0, bounceRays)), Lift, gpuShare_};
			std::vector<gpu::ShadeLight> out(count);
			if (soft)
				soft->resize(count);
			if (stop || !gpu_->Shade(points, settings, with.sky, jitter, lamps, sees, bouncedOnGpu, out, soft ? *soft : std::span<gpu::ShadeLight>()))
				return std::nullopt;
			return out;
		};

		// light reaching each triangle, for what it bounces: the same for every BSP-insert lit in the scene
		static const std::vector<Vector3f> none;
		std::shared_ptr<const std::vector<Vector3f>> bouncedHeld;
		if (quality.bounceRays > 0 || !probes.empty())
		{
			bouncedHeld = scene_->Bounced(sky, [&]() -> std::optional<std::vector<Vector3f>> {
				std::vector<Vector3f> bounced(scene_->normals.size());
				// props as if open to the sun and the sky they face, with no rays. There are a lot of them, and vrad has them
				// reflect nothing
				auto toSun = Scale(Narrow(sky.direction), -1.0f);
				for (auto i = scene_->solid; i < bounced.size(); ++i)
				{
					const auto& normal = scene_->normals[i];
					auto open = Add(Scale(Narrow(sky.sun), std::max(0.0f, Dot(normal, toSun))), Scale(Narrow(sky.ambient), 0.5f + 0.5f * normal.z));
					bounced[i] = Mul(open, scene_->reflectivity[i]);
				}
				std::optional<std::vector<gpu::ShadeLight>> onGpu;
				if (gpu_)
				{
					onGpu = shaded(scene_->solid, [&](std::size_t i, gpu::ShadePoint& point, int& cluster) {
						point.position = scene_->centres[i];
						point.normal = scene_->normals[i];
						cluster = scene_->clusters[i];
					}, scene_->lamps ? AllTerms : SunTerm | SkyTerm, coarse, 0, {});
				}
				if (onGpu)
				{
					for (std::size_t i = 0; i < scene_->solid; ++i)
						bounced[i] = Mul((*onGpu)[i][0], scene_->reflectivity[i]);
				}
				else
					traced(scene_->solid, [&](std::size_t i, Rays* rays) {
						auto direct = Direct(scene_->centres[i], scene_->normals[i], nullptr, sky, coarse, scene_->clusters[i],
							scene_->lamps ? AllTerms : SunTerm | SkyTerm, rays)[0];
						bounced[i] = Mul(direct, scene_->reflectivity[i]);
					});
				if (stop)
					return std::nullopt;
				return bounced;
			});
			if (!bouncedHeld)
				return std::nullopt;
		}
		const auto& bounced = bouncedHeld ? *bouncedHeld : none;

		RelitBspInsert relit{pages_, {}, std::vector<LightCube>(probes.size())};
		auto& pages = relit.pages;
		for (auto& page : pages)
			page.texels.resize(static_cast<std::size_t>(page.width) * static_cast<std::size_t>(page.height));
		// the sky and the bounce: slow, and smooth across a face
		auto gentle = [&](std::size_t i, Rays* rays) {
			const auto& luxel = luxels_[i];
			auto light = Direct(luxel.position, luxel.normal, luxel.bumped ? &luxel.bump : nullptr, sky, sampling, luxel.cluster, SkyTerm, rays);
			if (quality.bounceRays > 0)
			{
				// one bounce, each ray bringing back what the triangle it hits reflects; a rotation per luxel, so
				// neighbours don't share their misses
				float spin = static_cast<float>((i * 2654435761u) % 6283) / 1000.0f;
				auto indirect = Bounce(luxel.position, luxel.normal, bounced, quality.bounceRays, spin, rays);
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
			traced(luxels_.size(), [&](std::size_t i, Rays* rays) { buried_[i] = Buried(luxels_[i], rays) ? 1 : 0; });
		});
		// the worked luxels either side of one that isn't, each way it isn't on one, and not buried
		auto around = [&](const Luxel& luxel, auto&& each) {
			const auto& grid = grids_[luxel.grid];
			int xs[2] = {luxel.x, luxel.x};
			int ys[2] = {luxel.y, luxel.y};
			if (luxel.x % 2 != 0 && luxel.x + 1 != grid.width)
				xs[0] = luxel.x - 1, xs[1] = luxel.x + 1;
			if (luxel.y % 2 != 0 && luxel.y + 1 != grid.height)
				ys[0] = luxel.y - 1, ys[1] = luxel.y + 1;
			int count = 0;
			for (int y : ys)
			{
				for (int x : xs)
				{
					auto at = grid.luxels[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x)];
					if (at < 0 || buried_[static_cast<std::size_t>(at)])
						continue;
					each(static_cast<std::size_t>(at));
					++count;
				}
			}
			return count;
		};
		// the luxels lit for the sky and bounce: the worked ones, and those with none of them around
		std::vector<std::uint8_t> ownSmooth(luxels_.size());
		parallel(luxels_.size(), [&](std::size_t i) {
			ownSmooth[i] = worked(luxels_[i]) || around(luxels_[i], [](std::size_t) {}) == 0;
		});
		auto luxelPoint = [&](std::size_t i, gpu::ShadePoint& point, int& cluster) {
			const auto& luxel = luxels_[i];
			point.position = luxel.position;
			point.normal = luxel.normal;
			point.flags = luxel.bumped ? gpu::ShadeBumped : 0u;
			point.bump = luxel.bump;
			point.spin = static_cast<float>((i * 2654435761u) % 6283) / 1000.0f;
			cluster = luxel.cluster;
		};
		// the bounce on the GPU reads the triangles as it has them: the solid ones, the sky shell's, then the props'
		std::vector<Vector3f> bouncedOnGpu;
		if (gpu_ && !bounced.empty())
		{
			bouncedOnGpu.assign(scene_->corners.size() / 3, Vector3f{});
			for (std::size_t i = 0; i < bounced.size(); ++i)
				bouncedOnGpu[i < scene_->solid ? i : i + (scene_->propsAt - scene_->solid)] = bounced[i];
		}
		// on the GPU in one go: each luxel's sun and lamps, and the sky and bounce of those lit for them
		std::vector<std::array<Vector3f, 4>> smooth(luxels_.size());
		std::optional<std::vector<gpu::ShadeLight>> directOnGpu;
		if (gpu_)
		{
			std::vector<gpu::ShadeLight> soft;
			directOnGpu = shaded(luxels_.size(), [&](std::size_t i, gpu::ShadePoint& point, int& cluster) {
				luxelPoint(i, point, cluster);
				if (!ownSmooth[i])
					point.flags |= gpu::ShadeHard;
			}, quality.sun ? AllTerms : AllTerms & ~SunTerm, sampling, quality.bounceRays, bouncedOnGpu, &soft);
			if (directOnGpu)
			{
				for (std::size_t i = 0; i < luxels_.size(); ++i)
					smooth[i] = soft[i];
			}
		}
		if (!directOnGpu)
			traced(luxels_.size(), [&](std::size_t i, Rays* rays) {
				if (ownSmooth[i])
					smooth[i] = gentle(i, rays);
			});
		if (stop)
			return std::nullopt;

		std::vector<std::array<Vector3f, 4>> lit(luxels_.size());
		auto combine = [&](std::size_t i, Rays* rays) {
			const auto& luxel = luxels_[i];
			auto light = directOnGpu ? (*directOnGpu)[i]
									 : Direct(luxel.position, luxel.normal, luxel.bumped ? &luxel.bump : nullptr, sky, sampling, luxel.cluster,
										   (quality.sun ? SunTerm : 0u) | LampTerm | SurfaceTerm, rays);
			auto between = smooth[i];
			if (!ownSmooth[i])
			{
				between = {};
				int count = around(luxel, [&](std::size_t at) {
					for (std::size_t m = 0; m < 4; ++m)
						between[m] = Add(between[m], smooth[at][m]);
				});
				for (auto& value : between)
					value = Scale(value, 1.0f / static_cast<float>(count));
			}
			for (std::size_t m = 0; m < 4; ++m)
				lit[i][m] = Add(light[m], between[m]);
		};
		if (directOnGpu)
			parallel(luxels_.size(), [&](std::size_t i) { combine(i, nullptr); });
		else
			traced(luxels_.size(), combine);
		if (stop)
			return std::nullopt;

		// the sun apart, hard edged: it's only seen from far away
		std::vector<std::array<Vector3f, 4>> sunLit;
		if (!quality.sun)
		{
			sunLit.resize(luxels_.size());
			Sampling oneRay{1, sampling.sky};
			std::optional<std::vector<gpu::ShadeLight>> sunOnGpu;
			if (gpu_)
				sunOnGpu = shaded(luxels_.size(), luxelPoint, SunTerm, oneRay, 0, {});
			if (sunOnGpu)
			{
				for (std::size_t i = 0; i < luxels_.size(); ++i)
					sunLit[i] = (*sunOnGpu)[i];
			}
			else
				traced(luxels_.size(), [&](std::size_t i, Rays* rays) {
					const auto& luxel = luxels_[i];
					sunLit[i] = Direct(luxel.position, luxel.normal, luxel.bumped ? &luxel.bump : nullptr, sky, oneRay, luxel.cluster, SunTerm, rays);
				});
			if (stop)
				return std::nullopt;

			// the luxels that keep it, lit as soft as the rest of their light
			std::vector<std::size_t> kept;
			for (std::size_t i = 0; i < sunKept_.size(); ++i)
			{
				if (sunKept_[i])
					kept.push_back(i);
			}
			if (!kept.empty())
			{
				std::vector<std::array<Vector3f, 4>> keptSun(kept.size());
				std::optional<std::vector<gpu::ShadeLight>> keptOnGpu;
				if (gpu_)
					keptOnGpu = shaded(kept.size(), [&](std::size_t k, gpu::ShadePoint& point, int& cluster) { luxelPoint(kept[k], point, cluster); },
						SunTerm, sampling, 0, {});
				if (keptOnGpu)
				{
					for (std::size_t k = 0; k < kept.size(); ++k)
						keptSun[k] = (*keptOnGpu)[k];
				}
				else
					traced(kept.size(), [&](std::size_t k, Rays* rays) {
						const auto& luxel = luxels_[kept[k]];
						keptSun[k] = Direct(luxel.position, luxel.normal, luxel.bumped ? &luxel.bump : nullptr, sky, sampling, luxel.cluster, SunTerm, rays);
					});
				if (stop)
					return std::nullopt;
				for (std::size_t k = 0; k < kept.size(); ++k)
				{
					for (std::size_t m = 0; m < 4; ++m)
						lit[kept[k]][m] = Add(lit[kept[k]][m], keptSun[k][m]);
					sunLit[kept[k]] = {};
				}
			}
		}

		// FinalLightFace: each luxel the weighted samples around it, its face's and its neighbours'
		auto finish = [&](const std::vector<std::array<Vector3f, 4>>& from, std::vector<LightmapPage>& into) {
			parallel(grids_.size(), [&](std::size_t g) {
				const auto& grid = grids_[g];
				auto& texels = into[static_cast<std::size_t>(grid.page)].texels;
				auto write = [&](int x, int y, const std::array<Vector3f, 4>& light) {
					auto texel = grid.texel + static_cast<std::size_t>(y) * grid.pageWidth + static_cast<std::size_t>(x);
					for (int m = 0; m < (grid.bumped ? 4 : 1); ++m)
						texels[texel + static_cast<std::size_t>(m) * static_cast<std::size_t>(grid.width)] = Scale(light[static_cast<std::size_t>(m)], 1.0f / 255.0f);
				};
				if (grid.displacement)
				{
					// a mesh's buried luxels, as under a road laid over the ground, take their open neighbours' light: the
					// texture filter would bleed their dark into what shows
					auto count = static_cast<std::size_t>(grid.width) * static_cast<std::size_t>(grid.height);
					std::vector<std::array<Vector3f, 4>> light(count);
					std::vector<char> known(count, 0);
					for (std::size_t k = 0; k < count; ++k)
					{
						auto at = grid.luxels[k];
						if (at >= 0)
						{
							light[k] = from[static_cast<std::size_t>(at)];
							known[k] = !grid.mesh || !buried_[static_cast<std::size_t>(at)];
						}
					}
					for (int pass = 0; pass < 8; ++pass)
					{
						auto before = known;
						bool filled = false;
						for (int y = 0; y < grid.height; ++y)
						{
							for (int x = 0; x < grid.width; ++x)
							{
								auto k = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x);
								if (before[k] || grid.luxels[k] < 0)
									continue;
								std::array<Vector3f, 4> sum{};
								float weight = 0.0f;
								for (int dy = -1; dy <= 1; ++dy)
								{
									for (int dx = -1; dx <= 1; ++dx)
									{
										int nx = x + dx, ny = y + dy;
										if (nx < 0 || ny < 0 || nx >= grid.width || ny >= grid.height)
											continue;
										auto n = static_cast<std::size_t>(ny) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(nx);
										if (!before[n])
											continue;
										for (std::size_t m = 0; m < 4; ++m)
											sum[m] = Add(sum[m], light[n][m]);
										weight += 1.0f;
									}
								}
								if (weight > 0.0f)
								{
									for (std::size_t m = 0; m < 4; ++m)
										light[k][m] = Scale(sum[m], 1.0f / weight);
									known[k] = 1;
									filled = true;
								}
							}
						}
						if (!filled)
							break;
					}
					for (int y = 0; y < grid.height; ++y)
					{
						for (int x = 0; x < grid.width; ++x)
						{
							auto k = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x);
							if (grid.luxels[k] >= 0)
								write(x, y, light[k]);
						}
					}
					return;
				}

				auto count = static_cast<std::size_t>(grid.width) * static_cast<std::size_t>(grid.height);
				std::vector<std::array<Vector3f, 4>> sum(count);
				std::vector<float> weight(count, 0.0f);
				// AddDirectToRadial
				auto spread = [&](double s, double t, std::array<double, 2> mins, std::array<double, 2> maxs, const std::array<Vector3f, 4>& light,
								  bool bumped) {
					int sMin = std::max(static_cast<int>(mins[0]), 0);
					int tMin = std::max(static_cast<int>(mins[1]), 0);
					int sMax = std::min(static_cast<int>(maxs[0] + 0.9999) + 1, grid.width);
					int tMax = std::min(static_cast<int>(maxs[1] + 0.9999) + 1, grid.height);
					for (int x = sMin; x < sMax; ++x)
					{
						for (int y = tMin; y < tMax; ++y)
						{
							double s0 = std::max(mins[0] - x, -1.0);
							double t0 = std::max(mins[1] - y, -1.0);
							double s1 = std::min(maxs[0] - x, 1.0);
							double t1 = std::min(maxs[1] - y, 1.0);
							double area = (s1 - s0) * (t1 - t0);
							if (area <= Valid)
								continue;
							double r = std::max(std::abs(s - x), std::abs(t - y));
							auto w = static_cast<float>(area / std::max(r, 0.1));
							auto i = static_cast<std::size_t>(y) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(x);
							sum[i][0] = Add(sum[i][0], Scale(light[0], w));
							if (grid.bumped)
							{
								// a flat neighbour lights the bump ones with its flat light
								for (std::size_t m = 1; m < 4; ++m)
									sum[i][m] = Add(sum[i][m], bumped ? Scale(light[m], w) : Scale(light[0], w * 0.57735027f));
							}
							weight[i] += w;
						}
					}
				};
				for (auto at : grid.luxels)
				{
					if (at < 0)
						continue;
					const auto& sample = luxels_[static_cast<std::size_t>(at)];
					spread(sample.s, sample.t, {sample.mins[0], sample.mins[1]}, {sample.maxs[0], sample.maxs[1]}, from[static_cast<std::size_t>(at)],
						grid.bumped);
				}
				auto here = [&](const math::Vector3d& p) {
					return std::array<double, 2>{math::Dot(grid.axes[0], p) + grid.offsets[0], math::Dot(grid.axes[1], p) + grid.offsets[1]};
				};
				for (auto n : grid.neighbours)
				{
					const auto& other = grids_[n];
					// one with the sun in its pages and one without would bleed it over their edge
					if (!quality.sun && other.sunKept != grid.sunKept)
						continue;
					auto world = [&](double s, double t) { return other.origin + other.u * s + other.v * t; };
					for (auto at : other.luxels)
					{
						if (at < 0)
							continue;
						const auto& sample = luxels_[static_cast<std::size_t>(at)];
						auto middle = here(world(sample.s, sample.t));
						spread(middle[0], middle[1], here(world(sample.mins[0], sample.mins[1])), here(world(sample.maxs[0], sample.maxs[1])),
							from[static_cast<std::size_t>(at)], other.bumped);
					}
				}

				// a luxel no sample reached takes the nearest one that was
				constexpr float WeightEpsilon = 0.00001f;
				for (int y = 0; y < grid.height; ++y)
				{
					for (int x = 0; x < grid.width; ++x)
					{
						int best = -1;
						int bestDistance = std::numeric_limits<int>::max();
						for (int ring = 0; ring < std::max(grid.width, grid.height) && best < 0; ++ring)
						{
							for (int yy = y - ring; yy <= y + ring; ++yy)
							{
								for (int xx = x - ring; xx <= x + ring; ++xx)
								{
									if (xx < 0 || yy < 0 || xx >= grid.width || yy >= grid.height || (std::abs(xx - x) != ring && std::abs(yy - y) != ring))
										continue;
									auto i = static_cast<std::size_t>(yy) * static_cast<std::size_t>(grid.width) + static_cast<std::size_t>(xx);
									int distance = (xx - x) * (xx - x) + (yy - y) * (yy - y);
									if (weight[i] > WeightEpsilon && distance < bestDistance)
									{
										best = static_cast<int>(i);
										bestDistance = distance;
									}
								}
							}
						}
						if (best < 0)
							continue;
						std::array<Vector3f, 4> light;
						for (std::size_t m = 0; m < 4; ++m)
							light[m] = Scale(sum[static_cast<std::size_t>(best)][m], 1.0f / weight[static_cast<std::size_t>(best)]);
						write(x, y, light);
					}
				}
			});
		};
		finish(lit, pages);
		if (!quality.sun)
		{
			relit.sun = pages_;
			for (auto& page : relit.sun)
				page.texels.assign(static_cast<std::size_t>(page.width) * static_cast<std::size_t>(page.height), Vector3f{});
			finish(sunLit, relit.sun);
		}
		if (stop)
			return std::nullopt;

		// the six faces of a cube at each probe: light from the sky, off the BSP-insert and its glowing surfaces
		constexpr Vector3f Axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
		int probeRays = std::max(quality.bounceRays, 32);
		traced(probes.size(), [&](std::size_t i, Rays* rays) {
			int cluster = ClusterAt(Narrow(probes[i]));
			auto at = Add(Narrow(probes[i]), offset_);
			for (int face = 0; face < 6; ++face)
			{
				auto light = Direct(at, Axes[face], nullptr, sky, sampling, cluster, SkyTerm | SurfaceTerm, rays)[0];
				light = Add(light, Bounce(at, Axes[face], bounced, probeRays, static_cast<float>(face), rays));
				// cube faces are linear, as the engine reads them
				relit.probes[i].faces[static_cast<std::size_t>(face)] = Scale(light, 1.0f / 255.0f);
			}
		});
		if (stop)
			return std::nullopt;
		return relit;
	}
}
