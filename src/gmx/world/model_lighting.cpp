#include "gmx/world/model_lighting.h"

#include "gmx/world/bsp_insert_generators.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <utility>

namespace gmx::world
{
	namespace
	{
		constexpr int VisibilityLump = 4;
		constexpr int AmbientLightingHdrLump = 55;
		constexpr int AmbientLightingLump = 56;
		/// The old ambient lighting lumps: a CompressedLightCube per leaf, without an index
		constexpr std::size_t OldAmbientSize = 24;

		template <class T>
		T At(const gmxbsp::Bytes& bytes, std::size_t offset)
		{
			T value{};
			if (offset + sizeof(T) <= bytes.size())
				std::memcpy(&value, bytes.data() + offset, sizeof(T));
			return value;
		}

		/// An ambient cube's ColorRGBExp32 to linear light, as the engine reads them (engine.dll 0x1802a0e70 in 2026.09.17):
		/// without the 1/255 a lightmap's luxels have
		math::Vector3f Color(const std::uint8_t* rgbe)
		{
			float scale = std::ldexp(1.0f, static_cast<std::int8_t>(rgbe[3]));
			return {rgbe[0] * scale, rgbe[1] * scale, rgbe[2] * scale};
		}

		int FaceOf(const math::Vector3d& direction)
		{
			if (direction.x > 0.5)
				return 0;
			if (direction.x < -0.5)
				return 1;
			if (direction.y > 0.5)
				return 2;
			if (direction.y < -0.5)
				return 3;
			return direction.z > 0.0 ? 4 : 5;
		}

		void AddScaled(math::Vector3f& to, const math::Vector3f& v, float scale)
		{
			to.x += v.x * scale;
			to.y += v.y * scale;
			to.z += v.z * scale;
		}

		constexpr math::Vector3d FaceDirections[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};

		/// ComputeLightRadius (engine gl_drawlights.cpp): where the light falls under LIGHT_MIN_LIGHT_VALUE, halved in HDR
		float RadiusOf(const ModelLight& light, bool hdr)
		{
			constexpr float LightMinLightValue = 0.03f;
			constexpr float Endless = 2000.0f;
			float least = hdr ? LightMinLightValue * 0.5f : LightMinLightValue;
			float intensity = std::sqrt(light.intensity.x * light.intensity.x + light.intensity.y * light.intensity.y + light.intensity.z * light.intensity.z);
			if (light.quadraticAttn == 0.0f)
			{
				if (light.linearAttn == 0.0f)
					return Endless;
				return (intensity / least - light.constantAttn) / light.linearAttn;
			}
			float a = light.quadraticAttn, b = light.linearAttn, c = light.constantAttn - intensity / least;
			float discriminant = b * b - 4.0f * a * c;
			if (discriminant < 0.0f)
				return Endless;
			return std::max(0.0f, (-b + std::sqrt(discriminant)) / (2.0f * a));
		}

		ModelLight LightOf(const gmxbsp::WorldLight& w, bool hdr)
		{
			ModelLight light;
			light.origin = {w.origin[0], w.origin[1], w.origin[2]};
			light.intensity = {w.intensity[0], w.intensity[1], w.intensity[2]};
			light.normal = {w.normal[0], w.normal[1], w.normal[2]};
			light.cluster = w.cluster;
			light.type = w.type;
			light.style = w.style;
			light.stopdot = w.stopdot;
			light.stopdot2 = w.stopdot2;
			light.exponent = w.exponent;
			light.radius = w.radius;
			light.constantAttn = w.constantAttn;
			light.linearAttn = w.linearAttn;
			light.quadraticAttn = w.quadraticAttn;
			light.flags = w.flags;
			light.texinfo = w.texinfo;
			return LoadedLight(light, hdr);
		}

		/// One cluster's row of the PVS, decompressed
		void DecompressRow(const gmxbsp::Bytes& vis, std::size_t offset, int clusters, std::uint8_t* row)
		{
			std::size_t bytes = (static_cast<std::size_t>(clusters) + 7) / 8;
			std::size_t out = 0;
			while (out < bytes && offset < vis.size())
			{
				auto b = vis[offset++];
				if (b)
				{
					row[out++] = b;
					continue;
				}
				// a zero, then how many zeros
				if (offset >= vis.size())
					break;
				out += vis[offset++];
			}
		}
	}

	LightCube QuarterTurned(const LightCube& cube, int quarterTurns)
	{
		LightCube turned;
		for (int face = 0; face < 6; ++face)
			turned.faces[face] = cube.faces[FaceOf(QuarterTurned(FaceDirections[face], -quarterTurns))];
		return turned;
	}

	std::vector<std::uint8_t> OldAmbientLighting(const std::filesystem::path& bsp, bool hdr)
	{
		// dheader_t: ident, version, then lump_t { fileofs, filelen, version, fourCC } x 64
		constexpr std::size_t LumpCount = 64;
		std::ifstream in(bsp, std::ios::binary);
		std::array<std::int32_t, 2 + LumpCount * 4> header{};
		if (!in.read(reinterpret_cast<char*>(header.data()), sizeof(header)) || std::memcmp(header.data(), "VBSP", 4) != 0)
			return {};
		for (int lump : hdr ? std::initializer_list<int>{AmbientLightingHdrLump, AmbientLightingLump} : std::initializer_list<int>{AmbientLightingLump})
		{
			auto offset = header[2 + lump * 4];
			auto length = header[2 + lump * 4 + 1];
			auto version = header[2 + lump * 4 + 2];
			// fourCC: compressed
			if (length <= 0 || version == 1 || header[2 + lump * 4 + 3] != 0)
				continue;
			std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
			in.seekg(offset);
			if (in.read(reinterpret_cast<char*>(bytes.data()), length))
				return bytes;
			return {};
		}
		return {};
	}

	ModelLighting ModelLighting::FromMap(const gmxbsp::Map& map, bool hdr, std::span<const std::uint8_t> oldAmbient)
	{
		ModelLighting lighting;
		lighting.headNode_ = map.models.empty() ? 0 : map.models[0].headnode;
		lighting.nodes_.reserve(map.nodes.size());
		for (const auto& node : map.nodes)
			lighting.nodes_.push_back({node.planenum, {node.children[0], node.children[1]}});
		lighting.planes_.reserve(map.planes.size());
		for (const auto& plane : map.planes)
			lighting.planes_.push_back({{plane.normal[0], plane.normal[1], plane.normal[2]}, plane.dist});

		// as the engine: HDR where the map has it
		bool hdrAmbient = hdr && !map.leafAmbientLightingHdr.empty();
		const auto& index = hdrAmbient ? map.leafAmbientIndexHdr : map.leafAmbientIndex;
		const auto& samples = hdrAmbient ? map.leafAmbientLightingHdr : map.leafAmbientLighting;
		lighting.samples_.reserve(samples.size());
		for (const auto& sample : samples)
		{
			Sample s;
			for (int face = 0; face < 6; ++face)
				s.cube.faces[face] = Color(sample.cube + face * 4);
			s.position = {sample.position[0], sample.position[1], sample.position[2]};
			lighting.samples_.push_back(s);
		}
		lighting.leafs_.resize(map.leafs.size());
		if (samples.empty())
		{
			// an old map: one sample a leaf, in its middle
			if (oldAmbient.size() == map.leafs.size() * OldAmbientSize)
			{
				for (std::size_t i = 0; i < map.leafs.size(); ++i)
				{
					const auto& leaf = map.leafs[i];
					Sample s;
					for (int face = 0; face < 6; ++face)
						s.cube.faces[face] = Color(oldAmbient.data() + i * OldAmbientSize + face * 4);
					s.position = {(leaf.mins[0] + leaf.maxs[0]) * 0.5, (leaf.mins[1] + leaf.maxs[1]) * 0.5, (leaf.mins[2] + leaf.maxs[2]) * 0.5};
					lighting.samples_.push_back(s);
					lighting.leafs_[i] = {leaf.cluster, static_cast<std::uint32_t>(i), 1, -1};
				}
			}
			if (!lighting.samples_.empty())
			{
				lighting.ReadLightsAndVis(map, hdr);
				return lighting;
			}
		}
		std::uint32_t running = 0;
		for (std::size_t i = 0; i < map.leafs.size(); ++i)
		{
			auto& leaf = lighting.leafs_[i];
			leaf.cluster = map.leafs[i].cluster;
			if (i >= index.size())
				continue;
			// samples go in leaf order
			leaf.samples = index[i].ambientSampleCount;
			leaf.firstSample = running;
			running += leaf.samples;
			if (leaf.samples == 0 && index[i].firstAmbientSample != 0 && index[i].firstAmbientSample < map.leafs.size())
				leaf.borrow = static_cast<int>(index[i].firstAmbientSample);
		}
		lighting.ReadLightsAndVis(map, hdr);
		return lighting;
	}

	void ModelLighting::ReadLightsAndVis(const gmxbsp::Map& map, bool hdr)
	{
		const auto& worldLights = hdr && !map.worldLightsHdr.empty() ? map.worldLightsHdr : map.worldLights;
		lights_.reserve(worldLights.size());
		for (const auto& light : worldLights)
			lights_.push_back(LightOf(light, hdr));

		const auto& vis = map.stock[VisibilityLump].data;
		int clusters = At<std::int32_t>(vis, 0);
		if (clusters > 0 && vis.size() >= 4 + static_cast<std::size_t>(clusters) * 8)
		{
			clusters_ = clusters;
			std::size_t rowBytes = (static_cast<std::size_t>(clusters) + 7) / 8;
			pvs_.assign(rowBytes * clusters, 0);
			for (int c = 0; c < clusters; ++c)
			{
				auto offset = At<std::int32_t>(vis, 4 + static_cast<std::size_t>(c) * 8);
				if (offset > 0)
					DecompressRow(vis, static_cast<std::size_t>(offset), clusters, pvs_.data() + rowBytes * c);
			}
		}
	}

	std::vector<math::Vector3d> ModelLighting::SamplePositions() const
	{
		std::vector<math::Vector3d> positions;
		positions.reserve(samples_.size());
		for (const auto& sample : samples_)
			positions.push_back(sample.position);
		return positions;
	}

	ModelLighting ModelLighting::WithSamples(std::span<const LightCube> cubes) const
	{
		auto lighting = *this;
		for (std::size_t i = 0; i < lighting.samples_.size() && i < cubes.size(); ++i)
			lighting.samples_[i].cube = cubes[i];
		return lighting;
	}

	ModelLight LoadedLight(ModelLight light, bool hdr)
	{
		bool noAttenuation = light.constantAttn == 0.0f && light.linearAttn == 0.0f && light.quadraticAttn == 0.0f;
		if ((light.type == EmitSpotlight || light.type == EmitPoint) && noAttenuation)
			light.quadraticAttn = 1.0f;
		if (light.type == EmitSpotlight && light.exponent == 0.0f)
			light.exponent = 1.0f;
		if (light.radius < 1.0f)
			light.radius = RadiusOf(light, hdr);
		return light;
	}

	ModelLighting ModelLighting::OpenSky(const LightCube& cube, std::vector<ModelLight> lights)
	{
		ModelLighting lighting;
		lighting.headNode_ = -1;
		lighting.leafs_.push_back({0, 0, 1, -1});
		lighting.samples_.push_back({cube, {}});
		lighting.lights_ = std::move(lights);
		return lighting;
	}

	int ModelLighting::LeafAt(const math::Vector3d& point) const
	{
		int node = headNode_;
		while (node >= 0 && static_cast<std::size_t>(node) < nodes_.size())
		{
			const auto& n = nodes_[node];
			const auto& plane = planes_[n.plane];
			double d = math::Dot(plane.normal, point) - plane.dist;
			node = n.children[d >= 0.0 ? 0 : 1];
		}
		return -1 - node;
	}

	int ModelLighting::ClusterOf(int leaf) const
	{
		return leaf >= 0 && static_cast<std::size_t>(leaf) < leafs_.size() ? leafs_[leaf].cluster : -1;
	}

	bool ModelLighting::Blend(const Leaf& leaf, const math::Vector3d& point, LightCube& cube) const
	{
		if (leaf.samples == 0 || leaf.firstSample + leaf.samples > samples_.size())
			return false;
		cube = {};
		float total = 0.0f;
		for (std::uint32_t i = 0; i < leaf.samples; ++i)
		{
			const auto& sample = samples_[leaf.firstSample + i];
			auto offset = sample.position - point;
			float factor = 1.0f / (static_cast<float>(math::Dot(offset, offset)) + 1.0f);
			total += factor;
			for (int face = 0; face < 6; ++face)
				AddScaled(cube.faces[face], sample.cube.faces[face], factor);
		}
		for (auto& face : cube.faces)
			face = {face.x / total, face.y / total, face.z / total};
		return true;
	}

	bool ModelLighting::AmbientAt(int leaf, const math::Vector3d& point, LightCube& cube) const
	{
		if (samples_.empty())
			return false;
		if (leaf >= 0 && static_cast<std::size_t>(leaf) < leafs_.size())
		{
			if (Blend(leafs_[leaf], point, cube))
				return true;
			if (auto borrow = leafs_[leaf].borrow; borrow >= 0 && Blend(leafs_[borrow], point, cube))
				return true;
		}
		// in solid nothing names a neighbour: the nearest sample
		const Sample* nearest = nullptr;
		double best = std::numeric_limits<double>::infinity();
		for (const auto& sample : samples_)
		{
			auto offset = sample.position - point;
			if (double d = math::Dot(offset, offset); d < best)
			{
				best = d;
				nearest = &sample;
			}
		}
		cube = nearest->cube;
		return true;
	}

	bool ModelLighting::ClusterSees(int from, int to) const
	{
		// a point in solid sees everything, a light in solid nothing
		if (clusters_ == 0 || from < 0)
			return true;
		if (to < 0 || from >= clusters_ || to >= clusters_)
			return false;
		std::size_t rowBytes = (static_cast<std::size_t>(clusters_) + 7) / 8;
		return (pvs_[rowBytes * from + to / 8] >> (to % 8)) & 1;
	}

	namespace
	{
		/// r_worldlightmin
		constexpr double WorldLightMin = 0.0002;
		/// s_Grayscale
		constexpr math::Vector3d Grayscale{0.299, 0.587, 0.114};
		/// HASH_GRID_SIZEX, Y and Z: a light cache cell's size in bits
		constexpr int CellBits[3] = {5, 5, 7};

		math::Vector3d Wide(const math::Vector3f& v)
		{
			return math::Vector3d(v);
		}

		/// ComputeLightcacheBounds: the light cache cell a point is in
		void CellAround(const math::Vector3d& point, math::Vector3d& mins, math::Vector3d& maxs)
		{
			for (std::size_t k = 0; k < 3; ++k)
			{
				int cell = static_cast<int>(std::fabs(point[k])) >> CellBits[k];
				int low = (point[k] >= 0.0 ? cell : -(cell + 1)) * (1 << CellBits[k]);
				mins[k] = low;
				maxs[k] = low + (1 << CellBits[k]);
			}
		}

		/// IsSphereIntersectingCone
		bool SphereMeetsCone(const math::Vector3d& centre, double radius, const math::Vector3d& apex, const math::Vector3d& axis, double sine,
			double cosine)
		{
			auto back = apex - axis * (radius / sine);
			auto delta = centre - back;
			if (math::Dot(axis, delta) < math::Length(delta) * cosine)
				return false;
			delta = centre - apex;
			double length = math::Length(delta);
			if (-math::Dot(axis, delta) >= length * sine)
				return length <= radius;
			return true;
		}

		/// Engine_WorldLightDistanceFalloff without its radius check, which emit_surface keeps
		double Falloff(const ModelLight& light, const math::Vector3d& delta)
		{
			double distanceSq = math::Dot(delta, delta);
			switch (light.type)
			{
			case EmitSurface:
				if (light.radius != 0.0f && distanceSq > static_cast<double>(light.radius) * light.radius)
					return 0.0;
				return 1.0 / std::max(1.0, distanceSq);
			case EmitQuakeLight:
				return std::max(0.0, light.linearAttn - std::sqrt(distanceSq));
			case EmitPoint:
			case EmitSpotlight:
			{
				double distance = std::sqrt(distanceSq);
				return 1.0 / (light.constantAttn + light.linearAttn * distance + light.quadraticAttn * distanceSq);
			}
			default:
				return 1.0;
			}
		}

		/// Engine_WorldLightAngle
		double Angle(const ModelLight& light, const math::Vector3d& surfaceNormal, const math::Vector3d& delta)
		{
			auto normal = Wide(light.normal);
			switch (light.type)
			{
			case EmitSurface:
			{
				double dot = math::Dot(surfaceNormal, delta);
				if (dot < 0.0)
					return 0.0;
				double dot2 = -math::Dot(delta, normal);
				// ON_EPSILON / 10
				if (dot2 <= 0.001)
					return 0.0;
				return dot * dot2;
			}
			case EmitPoint:
			case EmitQuakeLight:
				return std::max(0.0, math::Dot(surfaceNormal, delta));
			case EmitSkyAmbient:
				return 1.0;
			case EmitSpotlight:
			{
				double dot = math::Dot(surfaceNormal, delta);
				if (dot < 0.0)
					return 0.0;
				double dot2 = -math::Dot(delta, normal);
				if (dot2 <= light.stopdot2)
					return 0.0;
				if (dot2 >= light.stopdot)
					return dot;
				double t = (dot2 - light.stopdot2) / (light.stopdot - light.stopdot2);
				return dot * (light.exponent == 0.0f || light.exponent == 1.0f ? t : std::pow(t, light.exponent));
			}
			case EmitSkylight:
				return std::max(0.0, -math::Dot(surfaceNormal, normal));
			default:
				return 0.0;
			}
		}

		/// AddWorldLightToLightCube
		void AddToCube(LightCube& cube, const ModelLight& light, const math::Vector3d& direction, double ratio)
		{
			if (ratio == 0.0)
				return;
			for (std::size_t face = 0; face < 6; ++face)
			{
				double t = math::Dot(FaceDirections[face], direction);
				if (t > 0.0)
					AddScaled(cube.faces[face], light.intensity, static_cast<float>(ratio * t));
			}
		}
	}

	ModelLightState LightModel(const ModelLighting& lighting, const math::Vector3d& point, const std::optional<Sun>& sun,
		const LightReaches& reaches)
	{
		ModelLightState state;
		int leaf = lighting.LeafAt(point);
		bool ambient = lighting.AmbientAt(leaf, point, state.cube);
		if (!ambient)
			state.cube = {};
		int cluster = lighting.ClusterOf(leaf);
		ModelLight sunLight;
		if (sun)
		{
			sunLight.type = EmitSkylight;
			sunLight.normal = sun->direction;
			sunLight.intensity = sun->intensity;
		}
		const auto& lights = lighting.Lights();
		auto lightOf = [&](int index) -> const ModelLight& { return index == SunLight ? sunLight : lights[static_cast<std::size_t>(index)]; };
		math::Vector3d mins, maxs;
		CellAround(point, mins, maxs);
		std::array<double, MaxLocalLights> illums{};
		bool hasSkylight = false;

		// LightIntensityAndDirectionInBox, then LightIntensityAndDirectionAtPoint without its radius check
		auto ratioOf = [&](int index, const ModelLight& light, math::Vector3d& direction) -> double {
			direction = {};
			auto origin = light.origin;
			switch (light.type)
			{
			case EmitSpotlight:
			case EmitSurface:
			{
				double sphere = math::Length(maxs - point);
				if (math::Length(origin - point) > sphere + light.radius)
					return 0.0;
				double cosine = light.type == EmitSpotlight ? light.stopdot2 : 0.0;
				double sine = light.type == EmitSpotlight ? std::sin(std::acos(cosine)) : 1.0;
				if (!SphereMeetsCone(point, sphere, origin, Wide(light.normal), sine, cosine))
					return 0.0;
				if (light.type == EmitSurface)
					break;
				[[fallthrough]];
			}
			case EmitPoint:
			{
				double distanceSq = 0.0;
				for (std::size_t k = 0; k < 3; ++k)
				{
					double d = origin[k] < mins[k] ? mins[k] - origin[k] : origin[k] > maxs[k] ? origin[k] - maxs[k] : 0.0;
					distanceSq += d * d;
				}
				if (distanceSq > static_cast<double>(light.radius) * light.radius)
					return 0.0;
				break;
			}
			case EmitSkylight:
				if (!reaches(index, point))
					return 0.0;
				direction = -Wide(light.normal);
				return 1.0;
			case EmitSkyAmbient:
				return 0.0;
			default:
				break;
			}
			auto delta = origin - point;
			double ratio = Falloff(light, delta);
			double brightest = std::max({light.intensity.x, light.intensity.y, light.intensity.z});
			if (light.type != EmitSurface && brightest * ratio < WorldLightMin)
				return 0.0;
			double distance = math::Length(delta);
			direction = distance > 0.0 ? delta * (1.0 / distance) : delta;
			if (!reaches(index, point))
				return 0.0;
			return ratio;
		};

		// AddWorldLightToLightingState
		auto add = [&](int index) {
			const ModelLight* light = &lightOf(index);
			if (light->type == EmitSkylight && hasSkylight)
				return;
			math::Vector3d direction;
			double ratio = ratioOf(index, *light, direction);
			if (ratio <= 0.0)
				return;
			if (light->type == EmitSkylight)
				hasSkylight = true;
			double angular = Angle(*light, direction, direction);
			double illum = ratio * math::Dot(Wide(light->intensity), Grayscale);
			if (light->type == EmitSurface || illum >= WorldLightMin)
			{
				if (state.count < MaxLocalLights)
				{
					state.locals[static_cast<std::size_t>(state.count)] = index;
					illums[static_cast<std::size_t>(state.count)] = illum;
					++state.count;
					return;
				}
				// FindDarkestWorldLight: swapped with the dimmest, which goes into the cube instead
				int darkest = -1;
				double least = illum;
				for (int j = 0; j < state.count; ++j)
				{
					if (illums[static_cast<std::size_t>(j)] < least)
					{
						least = illums[static_cast<std::size_t>(j)];
						darkest = j;
					}
				}
				if (darkest != -1)
				{
					std::swap(index, state.locals[static_cast<std::size_t>(darkest)]);
					std::swap(illum, illums[static_cast<std::size_t>(darkest)]);
					light = &lightOf(index);
					double gray = math::Dot(Wide(light->intensity), Grayscale);
					ratio = gray != 0.0 ? illum / gray : 0.0;
					if (light->type == EmitSkylight)
					{
						direction = {};
						angular = 1.0;
					}
					else
					{
						direction = math::Normalized(light->origin - point);
						angular = Angle(*light, direction, direction);
					}
				}
			}
			AddToCube(state.cube, *light, direction, ratio * angular);
		};

		for (std::size_t i = 0; i < lights.size(); ++i)
		{
			const auto& light = lights[i];
			if (light.type == EmitSkylight || light.type == EmitSkyAmbient || light.style != 0)
				continue;
			if (ambient && (light.flags & LightInAmbientCube))
				continue;
			if (!lighting.ClusterSees(cluster, light.cluster))
				continue;
			add(static_cast<int>(i));
		}
		if (sun)
			add(SunLight);
		return state;
	}
}
