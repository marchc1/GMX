#include "gmx/world/chunks.h"

#include "gmx/math/transform.h"
#include "gmx/world/brush_faces.h"
#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ranges>

namespace gmx::world
{
	namespace
	{
		/// STATIC_PROP_NO_SHADOW
		constexpr std::uint32_t NoShadow = 0x10;

		void AddShape(TriangleMesh& out, const TriangleMesh& shape, const math::Angle& angles, const math::Vector3d& origin, double scale)
		{
			auto placed = math::AngleMatrix(angles, origin);
			auto first = static_cast<std::uint32_t>(out.vertices.size());
			for (const auto& vertex : shape.vertices)
				out.vertices.push_back({math::VectorTransform(vertex.position * scale, placed), {0.0, 0.0}});
			std::vector<std::uint32_t> materials;
			for (const auto& name : shape.materials)
				materials.push_back(out.Material(name));
			for (const auto& triangle : shape.triangles)
				out.triangles.push_back({{first + triangle.vertices[0], first + triangle.vertices[1], first + triangle.vertices[2]},
					materials[triangle.material]});
		}
	}

	TriangleMesh StaticPropShadows(const gmxbsp::Map& map, const PropShapes& propShapes)
	{
		TriangleMesh out;
		const auto& props = map.staticProps;
		for (const auto& prop : props.props)
		{
			if ((prop.flags & NoShadow) || prop.propType >= props.names.size())
				continue;
			const auto& name = props.names[prop.propType];
			const auto* shape = propShapes(std::string_view(name.data(), strnlen(name.data(), name.size())));
			if (!shape || shape->Empty())
				continue;
			double scale = prop.uniformScale > 0.0f ? prop.uniformScale : 1.0;
			AddShape(out, *shape, {prop.angles[0], prop.angles[1], prop.angles[2]}, {prop.origin[0], prop.origin[1], prop.origin[2]}, scale);
		}
		return out;
	}

	ChunkCache::ChunkCache(std::shared_ptr<const World> world, std::size_t keep) : world_(std::move(world)), keep_(keep) {}

	std::shared_ptr<const GeneratedChunk> ChunkCache::Of(const ChunkKey& key)
	{
		{
			std::scoped_lock lock(mutex_);
			if (auto found = chunks_.find(key); found != chunks_.end())
			{
				found->second.second = ++asked_;
				return found->second.first;
			}
		}
		auto made = std::make_shared<const GeneratedChunk>(GenerateChunk(*world_, key));
		std::scoped_lock lock(mutex_);
		chunks_[key] = {made, ++asked_};
		while (chunks_.size() > keep_)
		{
			auto oldest = std::ranges::min_element(chunks_, {}, [](const auto& entry) { return entry.second.second; });
			chunks_.erase(oldest);
		}
		return made;
	}

	namespace
	{
		/// The chunks from low to high but skip's own triangles, which are its BSP-insert
		TriangleMesh Block(const World& world, const ChunkKey& low, const ChunkKey& high, const std::optional<ChunkKey>& skip,
			const math::Vector3d& origin, const PropShapes& propShapes, TriangleMesh* props, ChunkCache* cache,
			std::map<ChunkKey, std::pair<std::size_t, std::size_t>>* ranges)
		{
			TriangleMesh out;
			bool withProps = propShapes && props;
			auto addProps = [&](const ChunkContent& layer) {
				if (!withProps)
					return;
				for (const auto& prop : layer.props)
				{
					const auto* shape = propShapes(prop.model);
					if (shape && !shape->Empty())
						AddShape(*props, *shape, {prop.angles.x, prop.angles.y, prop.angles.z}, prop.origin - origin, prop.scale);
				}
			};
			for (auto x = low.x; x <= high.x; ++x)
				for (auto y = low.y; y <= high.y; ++y)
					for (auto z = low.z; z <= high.z; ++z)
					{
						ChunkKey around{x, y, z};
						if ((around == skip && !withProps) || OccupancyOf(world, ChunkBounds(around, world.chunkSize)) == Occupancy::Empty)
							continue;
						std::shared_ptr<const GeneratedChunk> generated =
							cache ? cache->Of(around) : std::make_shared<const GeneratedChunk>(GenerateChunk(world, around));
						auto first = out.triangles.size();
						for (const auto& layer : generated->layers)
						{
							addProps(layer);
							if (around == skip)
								continue;
							Append(out, layer.mesh, -origin);
							for (const auto& face : FacesOf(layer.brushes))
							{
								auto material = out.Material(face.side->material);
								auto start = static_cast<std::uint32_t>(out.vertices.size());
								for (const auto& point : face.points)
									out.vertices.push_back({point - origin, {0.0f, 0.0f}});
								for (std::uint32_t i = 2; i < face.points.size(); ++i)
									out.triangles.push_back({{start, start + i - 1, start + i}, material});
							}
						}
						if (ranges)
							(*ranges)[around] = {first, out.triangles.size()};
					}
			return out;
		}
	}

	TriangleMesh SurroundingsOf(const World& world, const ChunkKey& key, const math::Vector3d& origin, int rings, const PropShapes& propShapes,
		TriangleMesh* props, ChunkCache* cache)
	{
		ChunkKey low{key.x - rings, key.y - rings, key.z - rings};
		ChunkKey high{key.x + rings, key.y + rings, key.z + rings};
		return Block(world, low, high, key, origin, propShapes, props, cache, nullptr);
	}

	TriangleMesh BlockOf(const World& world, const ChunkKey& low, const ChunkKey& high, const math::Vector3d& origin,
		const PropShapes& propShapes, TriangleMesh* props, ChunkCache* cache, std::map<ChunkKey, std::pair<std::size_t, std::size_t>>* ranges)
	{
		return Block(world, low, high, std::nullopt, origin, propShapes, props, cache, ranges);
	}

	ChunkKey ChunkAt(const math::Vector3d& point, double chunkSize)
	{
		auto cell = [&](double value) { return static_cast<std::int64_t>(std::floor(value / chunkSize)); };
		return {cell(point.x), cell(point.y), cell(point.z)};
	}

	partition::Bounds ChunkBounds(const ChunkKey& key, double chunkSize)
	{
		math::Vector3d min{static_cast<double>(key.x) * chunkSize, static_cast<double>(key.y) * chunkSize,
			static_cast<double>(key.z) * chunkSize};
		return {min, min + math::Vector3d{chunkSize, chunkSize, chunkSize}};
	}

	GeneratedChunk GenerateChunk(const World& world, const ChunkKey& key, int detail)
	{
		GeneratedChunk chunk;
		chunk.request.key = key;
		chunk.request.detail = detail;
		chunk.request.seed = world.seed;
		chunk.request.bounds = ChunkBounds(key, std::ldexp(world.chunkSize, detail));

		for (std::size_t i = 0; i < world.layers.size(); ++i)
		{
			auto first = chunk.stamps.size();
			world.layers[i].generator->StampsIn(chunk.request, chunk.stamps);
			for (auto& stamp : chunk.stamps | std::views::drop(first))
				stamp.layer = i;
		}

		chunk.layers.resize(world.layers.size());
		std::vector<Stamp> others;
		for (std::size_t i = 0; i < world.layers.size(); ++i)
		{
			const auto& layer = world.layers[i];
			if (layer.generator->OccupancyIn(chunk.request.bounds) == Occupancy::Empty)
				continue;
			others.clear();
			for (const auto& stamp : chunk.stamps)
			{
				if (stamp.layer != i)
					others.push_back(stamp);
			}
			LayerReads reads;
			for (auto read : layer.reads)
				reads.Add(world.layers[read].name, &chunk.layers[read]);
			auto& content = chunk.layers[i];
			layer.generator->Generate(chunk.request, others, reads, content);
			// unique across the world, not just the layer
			for (auto& bspInsert : content.bspInserts)
				bspInsert.id = bspInsert.id.empty() ? layer.name : layer.name + "/" + bspInsert.id;
		}
		return chunk;
	}

	std::optional<double> SurfaceAt(const World& world, double x, double y, int detail)
	{
		for (const auto& layer : world.layers)
		{
			if (auto height = layer.generator->SurfaceAt(x, y, detail))
				return height;
		}
		return std::nullopt;
	}

	void SetMorphs(const World& world, GeneratedChunk& chunk)
	{
		int detail = chunk.request.detail;
		for (auto& layer : chunk.layers)
		{
			for (auto& vertex : layer.mesh.vertices)
			{
				auto here = SurfaceAt(world, vertex.position.x, vertex.position.y, detail);
				auto coarser = SurfaceAt(world, vertex.position.x, vertex.position.y, detail + 1);
				vertex.morph = here && coarser ? *coarser - *here : 0.0;
			}
		}
	}

	void SetSunReach(const World& world, GeneratedChunk& chunk, const math::Vector3d& travel)
	{
		auto toSun = math::Normalized(travel) * -1.0;
		double across = std::sqrt(toSun.x * toSun.x + toSun.y * toSun.y);
		// overhead nothing's in the way
		if (across < 1e-3)
			return;
		double sunSlope = toSun.z / across;
		double dx = toSun.x / across;
		double dy = toSun.y / across;
		// the ground's samples, further apart the further out: from a sixteenth of a chunk at this detail
		int detail = chunk.request.detail;
		double first = world.chunkSize / 16.0 * static_cast<double>(1 << detail);
		constexpr double Growth = 1.6;
		// the sun's edge, as a slope either side of where the ground meets it
		constexpr double Softness = 0.05;
		for (auto& layer : chunk.layers)
		{
			for (auto& vertex : layer.mesh.vertices)
			{
				const auto& p = vertex.position;
				double highest = -1e300;
				for (double reach = first; reach <= world.farRange; reach *= Growth)
				{
					if (auto height = SurfaceAt(world, p.x + dx * reach, p.y + dy * reach, detail))
						highest = std::max(highest, (*height - p.z) / reach);
				}
				vertex.sun = static_cast<float>(std::clamp((sunSlope - highest) / Softness + 0.5, 0.0, 1.0));
			}
		}
	}

	Occupancy OccupancyOf(const World& world, const partition::Bounds& region)
	{
		auto occupancy = Occupancy::Empty;
		for (const auto& layer : world.layers)
		{
			auto each = layer.generator->OccupancyIn(region);
			if (each == Occupancy::Full)
				return Occupancy::Full;
			if (each == Occupancy::Maybe)
				occupancy = Occupancy::Maybe;
		}
		return occupancy;
	}
}
