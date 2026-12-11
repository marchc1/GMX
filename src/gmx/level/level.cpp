#include "gmx/level/level.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <execution>
#include <format>
#include <numbers>
#include <utility>

namespace gmx::level
{
	namespace
	{
		/// Lets go of a lump once it's read
		void Drop(gmxmap::Map& map, int lump)
		{
			gmxmap::Bytes().swap(map.lumps[static_cast<std::size_t>(lump)].data);
		}

		template <class T>
		bool Read(gmxmap::Map& map, int lump, std::vector<T>& out, std::string& error)
		{
			const auto& data = map.lumps[static_cast<std::size_t>(lump)].data;
			if (data.size() % sizeof(T) != 0)
			{
				error = std::format("lump {} is {} bytes, not a whole number of {} byte records", lump, data.size(), sizeof(T));
				return false;
			}
			out = gmxmap::RecordsOf<T>(data);
			Drop(map, lump);
			return true;
		}

		/// VERTICES, whole or as their shapes. Shapes are made a record at a time, so the whole ones are never all held
		bool ReadVertices(gmxmap::Map& map, VertexUse use, Level& level, std::string& error)
		{
			if (use == VertexUse::Drawn)
				return Read(map, gmxmap::VerticesLump, level.vertices, error);
			const auto& data = map.lumps[gmxmap::VerticesLump].data;
			if (data.size() % sizeof(gmxmap::Vertex) != 0)
			{
				error = std::format("lump {} is {} bytes, not a whole number of {} byte records", static_cast<int>(gmxmap::VerticesLump), data.size(),
					sizeof(gmxmap::Vertex));
				return false;
			}
			level.shapeVertices.resize(data.size() / sizeof(gmxmap::Vertex));
			for (std::size_t v = 0; v < level.shapeVertices.size(); ++v)
			{
				gmxmap::Vertex whole;
				std::memcpy(&whole, data.data() + v * sizeof(whole), sizeof(whole));
				level.shapeVertices[v] = {{whole.position[0], whole.position[1], whole.position[2]}, whole.normal};
			}
			Drop(map, gmxmap::VerticesLump);
			return true;
		}

		std::atomic<std::shared_ptr<const Level>>& Loaded()
		{
			static std::atomic<std::shared_ptr<const Level>> level;
			return level;
		}

		std::atomic<LightRange (*)()> lightRangeSource = nullptr;

		/// The light's lumps in the range, and whether their counts fit the level's
		std::expected<void, std::string> ReadLight(gmxmap::Map& map, LightRange range, Level& level)
		{
			auto& light = level.light;
			light.range = range;
			if (range == LightRange::None)
				return {};
			bool hdr = range == LightRange::Hdr;
			std::string error;
			int lightmaps = hdr ? gmxmap::LightmapsHdrLump : gmxmap::LightmapsLump;
			int instances = hdr ? gmxmap::InstanceLightHdrLump : gmxmap::InstanceLightLump;
			int ambient = hdr ? gmxmap::AmbientHdrLump : gmxmap::AmbientLump;
			if (!gmxmap::ReadLightmaps(map.lumps[lightmaps].data, light.lightmaps, &error))
				return std::unexpected(error);
			Drop(map, lightmaps);
			if (!gmxmap::ReadInstanceLight(map.lumps[instances].data, light.instances, &error))
				return std::unexpected(error);
			Drop(map, instances);
			if (!gmxmap::ReadAmbient(map.lumps[ambient].data, light.ambient, &error) ||
				!Read(map, hdr ? gmxmap::WorldLightsHdrLump : gmxmap::WorldLightsLump, light.worldLights, error))
				return std::unexpected(error);
			Drop(map, ambient);
			light.baked = !light.lightmaps.columns.empty() || !light.lightmaps.meshes.empty();
			// lit before it had a LOD tree: the tree goes, as it has no light
			if (light.Baked() && !level.lodMeshes.empty() && light.lightmaps.meshes.size() == level.meshes.size())
			{
				level.lodNodes.clear();
				level.lodMeshes.clear();
			}
			if (light.Baked() && (light.lightmaps.columns.size() != level.columns.size() ||
				light.lightmaps.meshes.size() != level.meshes.size() + level.lodMeshes.size()))
				return std::unexpected("its lightmaps don't match its columns and meshes");
			if (!light.instances.empty() && light.instances.size() != level.instances.size())
				return std::unexpected("its instance light doesn't match its instances");
			for (std::size_t m = 0; m < light.lightmaps.meshes.size(); ++m)
			{
				const auto& lightmap = light.lightmaps.meshes[m];
				const auto& mesh = m < level.meshes.size() ? level.meshes[m] : level.lodMeshes[m - level.meshes.size()];
				if (!lightmap.luxels.empty() && (lightmap.width != mesh.chartWidth || lightmap.height != mesh.chartHeight))
					return std::unexpected("a mesh's lightmap isn't its chart's size");
			}
			return {};
		}
	}

	std::vector<gmxmap::Lightmap> Light::TakeMeshLightmaps() const
	{
		if (!lightmaps.meshes.empty())
			return std::exchange(lightmaps.meshes, {});
		gmxmap::StoredLump again;
		const auto* from = &stored;
		if (stored.data.empty() && stored.entry.length > 0)
		{
			again.lump = stored.lump;
			again.entry = stored.entry;
			if (!reread || !reread(again))
				return {};
			from = &again;
		}
		gmxmap::Bytes lump;
		gmxmap::Lightmaps read;
		std::string error;
		if (!gmxmap::Unpack(*from, lump, &error))
			return {};
		gmxmap::Bytes().swap(again.data);
		if (!gmxmap::ReadLightmaps(lump, read, &error))
			return {};
		return std::move(read.meshes);
	}

	void SetLightRangeSource(LightRange (*source)())
	{
		lightRangeSource = source;
	}

	LightRange CurrentLightRange()
	{
		auto* source = lightRangeSource.load();
		return source ? source() : LightRange::None;
	}

	std::array<bool, gmxmap::LumpCount> UnreadLightLumps(LightRange range)
	{
		std::array<bool, gmxmap::LumpCount> unread{};
		for (int lump = gmxmap::LightmapsLump; lump <= gmxmap::WorldLightsHdrLump; ++lump)
		{
			bool hdrLump = (lump - gmxmap::LightmapsLump) % 2 == 1;
			bool wanted = (range == LightRange::Ldr && !hdrLump) || (range == LightRange::Hdr && hdrLump);
			unread[static_cast<std::size_t>(lump)] = !wanted;
		}
		return unread;
	}

	std::expected<std::shared_ptr<Level>, std::string> Level::Load(std::string name, gmxmap::Map map, LightRange range, VertexUse use)
	{
		auto level = std::make_shared<Level>();
		level->name = std::move(name);
		level->entities = map.entities;
		std::string error;
		std::vector<gmxmap::World> worlds;
		if (!Read(map, gmxmap::WorldLump, worlds, error))
			return std::unexpected(error);
		if (worlds.size() != 1)
			return std::unexpected(std::format("WORLD holds {} records, not 1", worlds.size()));
		level->world = worlds.front();
		const auto& world = level->world;
		if (!(world.tileSize >= 1.0))
			return std::unexpected(std::format("its tile size is {}", world.tileSize));
		if (world.columnCount && (!(world.heightSpacing > 0.0) || world.samplesPerColumn < 2 ||
			std::abs((world.samplesPerColumn - 1) * world.heightSpacing - world.tileSize) > 1e-6))
			return std::unexpected("its heightfield's spacing doesn't fit its tiles");

		if (!gmxmap::ReadStrings(map.lumps[gmxmap::StringsLump].data, level->strings, &error))
			return std::unexpected(error);
		Drop(map, gmxmap::StringsLump);
		if (!gmxmap::ReadHullData(map.lumps[gmxmap::HullDataLump].data, level->hullData, &error))
			return std::unexpected(error);
		Drop(map, gmxmap::HullDataLump);
		if (!Read(map, gmxmap::MaterialsLump, level->materials, error) || !Read(map, gmxmap::TilesLump, level->tiles, error) ||
			!ReadVertices(map, use, *level, error) || !Read(map, gmxmap::IndicesLump, level->indices, error) ||
			!Read(map, gmxmap::MeshesLump, level->meshes, error) || !Read(map, gmxmap::ModelsLump, level->models, error) ||
			!Read(map, gmxmap::ModelMeshesLump, level->modelMeshes, error) || !Read(map, gmxmap::HullsLump, level->hulls, error) ||
			!Read(map, gmxmap::PiecesLump, level->pieces, error) || !Read(map, gmxmap::InstancesLump, level->instances, error) ||
			!Read(map, gmxmap::SeasLump, level->seas, error) || !Read(map, gmxmap::LodNodesLump, level->lodNodes, error) ||
			!Read(map, gmxmap::LodMeshesLump, level->lodMeshes, error))
			return std::unexpected(error);
		if (level->tiles.size() != world.tileCount || level->seas.size() != world.seaCount)
			return std::unexpected("its counts don't match WORLD's");

		// every index in range, so nothing past here checks
		auto within = [](std::uint64_t first, std::uint64_t count, std::size_t size) { return first + count <= size; };
		for (const auto& tile : level->tiles)
		{
			if (!within(tile.meshFirst, tile.meshCount, level->meshes.size()) ||
				!within(tile.instanceFirst, tile.instanceCount, level->instances.size()) ||
				!within(tile.pieceFirst, tile.pieceCount, level->pieces.size()))
				return std::unexpected("a tile's ranges are past their lumps");
		}
		auto meshFits = [&](const gmxmap::Mesh& mesh) {
			if (!within(mesh.vertexFirst, mesh.vertexCount, level->VertexCount()) ||
				!within(mesh.indexFirst, mesh.indexCount, level->indices.size()) || mesh.material >= level->materials.size())
				return false;
			for (std::uint32_t i = 0; i < mesh.indexCount; ++i)
			{
				if (level->indices[mesh.indexFirst + i] >= mesh.vertexCount)
					return false;
			}
			return true;
		};
		for (const auto& mesh : level->meshes)
		{
			if (!meshFits(mesh))
				return std::unexpected("a mesh's ranges are past their lumps");
		}
		for (const auto& mesh : level->modelMeshes)
		{
			if (!meshFits(mesh))
				return std::unexpected("a model mesh's ranges are past their lumps");
		}
		for (const auto& mesh : level->lodMeshes)
		{
			if (!meshFits(mesh))
				return std::unexpected("a LOD mesh's ranges are past their lumps");
		}
		for (const auto& node : level->lodNodes)
		{
			if ((node.childCount && !within(node.firstChild, node.childCount, level->lodNodes.size())) ||
				!within(node.meshFirst, node.meshCount, level->lodMeshes.size()))
				return std::unexpected("a LOD node's ranges are past their lumps");
		}
		for (const auto& tile : level->tiles)
		{
			if (!level->lodNodes.empty() && tile.lodNode != gmxmap::NoIndex && tile.lodNode >= level->lodNodes.size())
				return std::unexpected("a tile's LOD node is past LOD_NODES");
		}
		for (const auto& model : level->models)
		{
			if (model.name >= level->strings.size())
				return std::unexpected("a model's name is past STRINGS");
			if (model.kind == gmxmap::EmbeddedModel && (!within(model.meshFirst, model.meshCount, level->modelMeshes.size()) ||
				!within(model.hullFirst, model.hullCount, level->hulls.size())))
				return std::unexpected("a model's ranges are past their lumps");
		}
		for (const auto& hull : level->hulls)
		{
			if (!within(hull.vertexFirst, hull.vertexCount, level->hullData.vertices.size()) ||
				!within(hull.planeFirst, hull.planeCount, level->hullData.planes.size()))
				return std::unexpected("a hull's ranges are past HULL_DATA");
		}
		for (const auto& piece : level->pieces)
		{
			if (piece.hull >= level->hulls.size() || (piece.faceMesh != gmxmap::NoIndex && piece.faceMesh >= level->meshes.size()))
				return std::unexpected("a piece's indices are past their lumps");
		}
		for (const auto& instance : level->instances)
		{
			if (instance.model >= level->models.size())
				return std::unexpected("an instance's model is past MODELS");
		}
		for (const auto& material : level->materials)
		{
			if (material.name >= level->strings.size() ||
				(material.surfaceProp != gmxmap::NoIndex && material.surfaceProp >= level->strings.size()))
				return std::unexpected("a material's strings are past STRINGS");
		}

		level->hullBounds.reserve(level->hulls.size());
		for (const auto& hull : level->hulls)
		{
			partition::Bounds bounds{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
			for (std::uint32_t v = 0; v < hull.vertexCount; ++v)
			{
				const auto& p = level->hullData.vertices[hull.vertexFirst + v].position;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					bounds.min[axis] = std::min(bounds.min[axis], static_cast<double>(p[axis]));
					bounds.max[axis] = std::max(bounds.max[axis], static_cast<double>(p[axis]));
				}
			}
			level->hullBounds.push_back(bounds);
		}

		level->meshBounds.reserve(level->meshes.size());
		for (const auto& mesh : level->meshes)
		{
			partition::Bounds bounds{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
			for (std::uint32_t v = 0; v < mesh.vertexCount; ++v)
			{
				const auto shape = level->Shape(mesh.vertexFirst + v);
				const auto& p = shape.position;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					bounds.min[axis] = std::min(bounds.min[axis], static_cast<double>(p[axis]));
					bounds.max[axis] = std::max(bounds.max[axis], static_cast<double>(p[axis]));
				}
			}
			level->meshBounds.push_back(bounds);
		}

		for (std::uint32_t i = 0; i < level->tiles.size(); ++i)
		{
			const auto& tile = level->tiles[i];
			level->tileIndex_.emplace(Key{tile.index[0], tile.index[1], tile.index[2]}, i);
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				auto below = static_cast<std::int32_t>(std::ceil(-tile.boundsMin[axis] / world.tileSize));
				auto above = static_cast<std::int32_t>(std::ceil(tile.boundsMax[axis] / world.tileSize)) - 1;
				level->overhang_ = std::max({level->overhang_, below, above});
			}
		}

		const auto& columnLump = map.lumps[gmxmap::ColumnsLump].data;
		if (columnLump.size() < static_cast<std::size_t>(world.columnCount) * sizeof(gmxmap::Column))
			return std::unexpected("COLUMNS is shorter than its records");
		level->columns.resize(world.columnCount);
		for (std::uint32_t i = 0; i < world.columnCount; ++i)
		{
			auto& column = level->columns[i];
			std::memcpy(&column.record, columnLump.data() + static_cast<std::size_t>(i) * sizeof(gmxmap::Column), sizeof(gmxmap::Column));
			if (column.record.material >= level->materials.size())
				return std::unexpected("a column's material is past MATERIALS");
			gmxmap::ColumnSamples samples;
			if (!gmxmap::ReadColumnSamples(columnLump, column.record.dataOffset, world.samplesPerColumn, samples, &error))
				return std::unexpected(error);
			column.heights = std::move(samples.heights);
			column.blend = std::move(samples.blend);
			column.holes = std::move(samples.holes);
			level->columnIndex_.emplace(Key{column.record.index[0], column.record.index[1], 0}, i);
		}
		Drop(map, gmxmap::ColumnsLump);

		auto grow = [&](const math::Vector3d& low, const math::Vector3d& high) {
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				level->extent.min[axis] = std::min(level->extent.min[axis], low[axis]);
				level->extent.max[axis] = std::max(level->extent.max[axis], high[axis]);
			}
		};
		for (const auto& tile : level->tiles)
		{
			auto bounds = level->BoundsOf(tile);
			grow(bounds.min, bounds.max);
		}
		for (const auto& column : level->columns)
		{
			math::Vector3d corner{column.record.index[0] * world.tileSize, column.record.index[1] * world.tileSize, 0.0};
			double a = column.record.heightMin * world.heightScale + world.heightOffset;
			double b = column.record.heightMax * world.heightScale + world.heightOffset;
			grow({corner.x, corner.y, std::min(a, b)}, {corner.x + world.tileSize, corner.y + world.tileSize, std::max(a, b)});
		}

		if (auto light = ReadLight(map, range, *level); !light)
			return std::unexpected(light.error());
		const auto& ambient = level->light.ambient;
		level->ambientPositions_.resize(ambient.samples.size());
		// each sample's grid cell, then the samples sorted by it
		constexpr std::uint32_t NoSample = 0xFFFFFFFF;
		std::vector<std::pair<Key, std::uint32_t>> keyed(ambient.samples.size(), {Key{}, NoSample});
		std::for_each(std::execution::par, ambient.cells.begin(), ambient.cells.end(), [&](const auto& cell) {
			for (std::uint32_t s = cell.sampleFirst; s < cell.sampleFirst + cell.sampleCount && s < keyed.size(); ++s)
			{
				auto& at = level->ambientPositions_[s];
				for (std::size_t axis = 0; axis < 3; ++axis)
					at[axis] = (cell.index[axis] + ambient.samples[s].position[axis] / 65536.0) * world.tileSize;
				keyed[s] = {AmbientKey(at), s};
			}
		});
		std::sort(std::execution::par, keyed.begin(), keyed.end(), [](const auto& a, const auto& b) {
			return std::tie(a.first.x, a.first.y, a.first.z, a.second) < std::tie(b.first.x, b.first.y, b.first.z, b.second);
		});
		level->ambientByCell_.reserve(keyed.size());
		for (std::size_t i = 0; i < keyed.size();)
		{
			auto key = keyed[i].first;
			auto first = static_cast<std::uint32_t>(level->ambientByCell_.size());
			for (; i < keyed.size() && keyed[i].first.x == key.x && keyed[i].first.y == key.y && keyed[i].first.z == key.z; ++i)
			{
				if (keyed[i].second != NoSample)
					level->ambientByCell_.push_back(keyed[i].second);
			}
			auto last = static_cast<std::uint32_t>(level->ambientByCell_.size());
			if (last > first)
				level->ambientIndex_.emplace(key, std::pair(first, last));
		}
		return level;
	}

	Level::Key Level::AmbientKey(const math::Vector3d& point)
	{
		return {static_cast<std::int32_t>(std::floor(point.x / AmbientGrid)), static_cast<std::int32_t>(std::floor(point.y / AmbientGrid)),
			static_cast<std::int32_t>(std::floor(point.z / AmbientGrid))};
	}

	std::optional<Level::Cube> Level::AmbientAt(const math::Vector3d& point) const
	{
		if (ambientPositions_.empty())
			return std::nullopt;
		std::vector<std::uint32_t> near;
		auto key = AmbientKey(point);
		for (int dz = -1; dz <= 1; ++dz)
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx)
				{
					auto found = ambientIndex_.find(Key{key.x + dx, key.y + dy, key.z + dz});
					if (found != ambientIndex_.end())
						near.insert(near.end(), ambientByCell_.begin() + found->second.first, ambientByCell_.begin() + found->second.second);
				}

		// the ground's lattice points around it, when they're further apart than the cells reach
		double step = gmxmap::GroundAmbientStep(world);
		if (step > AmbientGrid)
		{
			double nx = std::floor(point.x / step - 0.5);
			double ny = std::floor(point.y / step - 0.5);
			for (int j = 0; j <= 1; ++j)
				for (int i = 0; i <= 1; ++i)
				{
					double x = (nx + i + 0.5) * step;
					double y = (ny + j + 0.5) * step;
					auto ground = GroundHeight(x, y);
					if (!ground)
						continue;
					for (double above : gmxmap::GroundAmbientHeights)
					{
						math::Vector3d at{x, y, *ground + above};
						// vrad's ground height can round into the next cell
						auto low = AmbientKey(at - math::Vector3d{0.0, 0.0, 8.0});
						auto high = AmbientKey(at + math::Vector3d{0.0, 0.0, 8.0});
						for (auto cellKey : {low, high})
						{
							auto found = ambientIndex_.find(cellKey);
							if (found == ambientIndex_.end())
								continue;
							for (auto k = found->second.first; k < found->second.second; ++k)
							{
								auto s = ambientByCell_[k];
								auto delta = ambientPositions_[s] - at;
								if (std::abs(delta.x) < 1.0 && std::abs(delta.y) < 1.0 && std::abs(delta.z) < 8.0)
									near.push_back(s);
							}
							if (high == low)
								break;
						}
					}
				}
		}
		std::sort(near.begin(), near.end());
		near.erase(std::unique(near.begin(), near.end()), near.end());

		Cube cube{};
		double total = 0.0;
		for (auto s : near)
		{
			auto delta = ambientPositions_[s] - point;
			double weight = 1.0 / (math::Dot(delta, delta) + 1.0);
			total += weight;
			for (std::size_t face = 0; face < 6; ++face)
			{
				const auto& c = light.ambient.samples[s].cube[face];
				float scale = static_cast<float>(weight) * std::ldexp(1.0f / 255.0f, c.exponent);
				cube[face].x += c.r * scale;
				cube[face].y += c.g * scale;
				cube[face].z += c.b * scale;
			}
		}
		if (total <= 0.0)
			return std::nullopt;
		for (auto& face : cube)
			face = (math::Vector3d(face) * (1.0 / total)).ToFloat();
		return cube;
	}

	math::Vector3d Level::Corner(const gmxmap::Tile& tile) const
	{
		return {tile.index[0] * world.tileSize, tile.index[1] * world.tileSize, tile.index[2] * world.tileSize};
	}

	partition::Bounds Level::BoundsOf(const gmxmap::Tile& tile) const
	{
		auto corner = Corner(tile);
		return {corner + math::Vector3d{tile.boundsMin[0], tile.boundsMin[1], tile.boundsMin[2]},
			corner + math::Vector3d{tile.boundsMax[0], tile.boundsMax[1], tile.boundsMax[2]}};
	}

	const gmxmap::Tile* Level::TileAt(std::int32_t x, std::int32_t y, std::int32_t z) const
	{
		auto found = tileIndex_.find(Key{x, y, z});
		return found == tileIndex_.end() ? nullptr : &tiles[found->second];
	}

	std::int32_t Level::TileIndexOf(double coordinate) const
	{
		double index = std::floor(coordinate / world.tileSize);
		return static_cast<std::int32_t>(std::clamp(index, -2147483647.0, 2147483647.0));
	}

	const Column* Level::ColumnAt(std::int32_t x, std::int32_t y) const
	{
		auto found = columnIndex_.find(Key{x, y, 0});
		return found == columnIndex_.end() ? nullptr : &columns[found->second];
	}

	double Level::SampleHeight(const Column& column, std::uint32_t i, std::uint32_t j) const
	{
		return column.heights[static_cast<std::size_t>(j) * world.samplesPerColumn + i] * world.heightScale + world.heightOffset;
	}

	math::Vector3d Level::SamplePoint(const Column& column, std::uint32_t i, std::uint32_t j) const
	{
		return {column.record.index[0] * world.tileSize + i * world.heightSpacing, column.record.index[1] * world.tileSize + j * world.heightSpacing,
			SampleHeight(column, i, j)};
	}

	bool Level::IsHole(const Column& column, std::uint32_t i, std::uint32_t j) const
	{
		auto at = static_cast<std::size_t>(j) * world.samplesPerColumn + i;
		return (column.holes[at / 8] >> (at % 8)) & 1;
	}

	std::optional<double> Level::GroundHeight(double x, double y) const
	{
		if (columns.empty())
			return std::nullopt;
		const auto* column = ColumnAt(TileIndexOf(x), TileIndexOf(y));
		if (!column)
			return std::nullopt;
		double u = (x - column->record.index[0] * world.tileSize) / world.heightSpacing;
		double v = (y - column->record.index[1] * world.tileSize) / world.heightSpacing;
		auto last = world.samplesPerColumn - 2;
		auto i = static_cast<std::uint32_t>(std::clamp(std::floor(u), 0.0, static_cast<double>(last)));
		auto j = static_cast<std::uint32_t>(std::clamp(std::floor(v), 0.0, static_cast<double>(last)));
		if (IsHole(*column, i, j))
			return std::nullopt;
		double fu = std::clamp(u - i, 0.0, 1.0);
		double fv = std::clamp(v - j, 0.0, 1.0);
		double h00 = SampleHeight(*column, i, j);
		double h10 = SampleHeight(*column, i + 1, j);
		double h11 = SampleHeight(*column, i + 1, j + 1);
		double h01 = SampleHeight(*column, i, j + 1);
		// east of the diagonal: (0,0) (1,0) (1,1). North of it: (0,0) (1,1) (0,1)
		if (fu >= fv)
			return h00 + (h10 - h00) * fu + (h11 - h10) * fv;
		return h00 + (h11 - h01) * fu + (h01 - h00) * fv;
	}

	const std::string& Level::MaterialName(std::uint32_t material) const
	{
		static const std::string none;
		return material < materials.size() ? strings[materials[material].name] : none;
	}

	Level::SurfaceInfo Level::Surface(std::uint32_t material) const
	{
		if (material >= materials.size())
			return {};
		SurfaceInfo info;
		info.name = strings[materials[material].name].c_str();
		info.props = material < surfaceIndices.size() ? surfaceIndices[material] : 0;
		info.flags = static_cast<std::uint16_t>(materials[material].surfaceFlags);
		return info;
	}

	void Level::ResolveSurfaces(const std::function<int(const char* name)>& indexOf)
	{
		surfaceIndices.assign(materials.size(), 0);
		for (std::size_t i = 0; i < materials.size(); ++i)
		{
			const auto& surface = materials[i].surfaceProp == gmxmap::NoIndex ? std::string("default") : strings[materials[i].surfaceProp];
			surfaceIndices[i] = static_cast<std::int16_t>(std::max(indexOf(surface.c_str()), 0));
		}
	}

	const std::string& Level::String(std::uint32_t index) const
	{
		static const std::string none;
		return index < strings.size() ? strings[index] : none;
	}

	std::vector<std::pair<const char*, std::size_t>> Level::BytesByPart() const
	{
		auto capacity = [](const auto& list) { return list.capacity() * sizeof(list[0]); };
		std::size_t text = entities.capacity();
		for (const auto& string : strings)
			text += string.capacity() + sizeof(std::string);
		std::size_t ground = capacity(columns);
		for (const auto& column : columns)
			ground += capacity(column.heights) + capacity(column.blend) + capacity(column.holes);
		auto luxels = [](const std::vector<gmxmap::Lightmap>& lightmaps) {
			std::size_t bytes = lightmaps.capacity() * sizeof(gmxmap::Lightmap);
			for (const auto& lightmap : lightmaps)
				bytes += lightmap.luxels.capacity() * sizeof(gmxmap::ColorRGBExp32);
			return bytes;
		};
		std::size_t instanceLight = capacity(light.instances);
		for (const auto& colours : light.instances)
			instanceLight += capacity(colours);
		std::size_t lookups = capacity(ambientPositions_) + capacity(ambientByCell_) + capacity(surfaceIndices);
		for (const auto* index : {&tileIndex_, &columnIndex_})
			lookups += index->size() * (sizeof(Key) + sizeof(std::uint32_t) + 2 * sizeof(void*)) + index->bucket_count() * sizeof(void*);
		lookups += ambientIndex_.size() * (sizeof(Key) + 8 + 2 * sizeof(void*)) + ambientIndex_.bucket_count() * sizeof(void*);
		return {
			{"vertices", capacity(vertices) + capacity(shapeVertices)},
			{"indices", capacity(indices)},
			{"meshes", capacity(meshes) + capacity(modelMeshes) + capacity(lodMeshes) + capacity(meshBounds)},
			{"ground", ground},
			{"instances", capacity(instances)},
			{"hulls", capacity(hulls) + capacity(hullBounds) + capacity(hullData.vertices) + capacity(hullData.planes) + capacity(pieces)},
			{"tiles, models, materials and LOD nodes", capacity(tiles) + capacity(models) + capacity(materials) + capacity(lodNodes)},
			{"text", text},
			{"column lightmaps", luxels(light.lightmaps.columns)},
			{"mesh lightmaps", luxels(light.lightmaps.meshes)},
			{"packed lightmaps", light.stored.data.capacity()},
			{"instance light", instanceLight},
			{"ambient light", capacity(light.ambient.cells) + capacity(light.ambient.samples) + capacity(light.worldLights)},
			{"lookups", lookups},
		};
	}

	std::size_t Level::Bytes() const
	{
		std::size_t bytes = 0;
		for (const auto& [part, partBytes] : BytesByPart())
			bytes += partBytes;
		return bytes;
	}

	math::Vector3f InstanceAngles(const gmxmap::Instance& instance)
	{
		double x = instance.rotation[0], y = instance.rotation[1], z = instance.rotation[2], w = instance.rotation[3];
		math::Vector3d forward{1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + w * z), 2.0 * (x * z - w * y)};
		math::Vector3d left{2.0 * (x * y - w * z), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z + w * x)};
		double upZ = 1.0 - 2.0 * (x * x + y * y);
		constexpr double ToDegrees = 180.0 / std::numbers::pi;
		double flat = std::sqrt(forward.x * forward.x + forward.y * forward.y);
		double pitch = std::atan2(-forward.z, flat);
		double yaw = flat > 0.001 ? std::atan2(forward.y, forward.x) : std::atan2(-left.x, left.y);
		double roll = flat > 0.001 ? std::atan2(left.z, upZ) : 0.0;
		return {static_cast<float>(pitch * ToDegrees), static_cast<float>(yaw * ToDegrees), static_cast<float>(roll * ToDegrees)};
	}

	double InstanceRadius(const Level& level, const gmxmap::Instance& instance)
	{
		const auto& model = level.models[instance.model];
		double reach = 0.0;
		for (std::size_t axis = 0; axis < 3; ++axis)
			reach = std::max({reach, std::abs(static_cast<double>(model.boundsMin[axis])), std::abs(static_cast<double>(model.boundsMax[axis]))});
		return reach * std::sqrt(3.0) * instance.scale;
	}

	bool Submerged(const Level& level, const Column& column, double depth)
	{
		const auto& world = level.world;
		double top = column.record.heightMax * world.heightScale + world.heightOffset;
		double x0 = column.record.index[0] * world.tileSize, y0 = column.record.index[1] * world.tileSize;
		for (const auto& sea : level.seas)
		{
			if (sea.areaMin[0] <= x0 && sea.areaMin[1] <= y0 && sea.areaMax[0] >= x0 + world.tileSize && sea.areaMax[1] >= y0 + world.tileSize &&
				top < sea.surface - depth)
				return true;
		}
		return false;
	}

	std::shared_ptr<const Level> CurrentLevel()
	{
		return Loaded().load();
	}

	void SetCurrentLevel(std::shared_ptr<const Level> level)
	{
		Loaded().store(std::move(level));
	}
}
