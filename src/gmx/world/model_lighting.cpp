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

		/// With Mod_LoadWorldlights' fixups: no attenuation is quadratic, a spot's exponent at least 1, and a radius under 1
		/// worked out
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
			bool noAttenuation = light.constantAttn == 0.0f && light.linearAttn == 0.0f && light.quadraticAttn == 0.0f;
			if ((light.type == EmitSpotlight || light.type == EmitPoint) && noAttenuation)
				light.quadraticAttn = 1.0f;
			if (light.type == EmitSpotlight && light.exponent == 0.0f)
				light.exponent = 1.0f;
			if (light.radius < 1.0f)
				light.radius = RadiusOf(light, hdr);
			return light;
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
}
