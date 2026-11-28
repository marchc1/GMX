#include "gmx/world/world.h"

#include "gmx/world/flat_ground.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <span>

namespace gmx::world
{
	namespace
	{
		constexpr int BrushesLump = 18;
		constexpr std::int32_t SurfSky2d = 0x2;
		constexpr std::int32_t SurfSky = 0x4;

		/// dbrush_t
		struct Brush
		{
			std::int32_t firstSide;
			std::int32_t sideCount;
			std::int32_t contents;
		};

		std::string_view TextOf(const gmxbsp::Bytes& data)
		{
			std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
			auto end = text.find('\0');
			return end == std::string_view::npos ? text : text.substr(0, end);
		}

		std::expected<std::unique_ptr<Ground>, std::string> GroundOf(const KeyValues& settings)
		{
			auto generator = settings.Get("generator").value_or("");
			if (generator == "flat")
			{
				auto height = settings.Number("height");
				if (!height)
					return std::unexpected("gmx_world: the flat generator needs a height");
				GroundSurface surface{*height, std::string(settings.Get("material").value_or(""))};
				if (auto prop = settings.Get("surfaceprop"))
					surface.surfaceProp = std::string(*prop);
				for (auto [key, axis] : {std::pair{"uaxis", &surface.u}, std::pair{"vaxis", &surface.v}})
				{
					auto text = settings.Get(key);
					if (!text)
						continue;
					auto parsed = TextureAxis::Parse(*text);
					if (!parsed)
						return std::unexpected(std::format("gmx_world: {} \"{}\" isn't \"[x y z shift] scale\"", key, *text));
					*axis = *parsed;
				}
				return std::make_unique<FlatGround>(std::move(surface));
			}
			return std::unexpected(std::format("gmx_world: unknown generator \"{}\"", generator));
		}

		/// A brush's bounds, from its axial sides
		std::optional<partition::Bounds> BoundsOf(const gmxbsp::Map& map, const Brush& brush)
		{
			constexpr double Unset = 1e300;
			math::Vector3d lo{-Unset, -Unset, -Unset};
			math::Vector3d hi{Unset, Unset, Unset};
			for (std::int32_t s = brush.firstSide; s < brush.firstSide + brush.sideCount; ++s)
			{
				if (s < 0 || static_cast<std::size_t>(s) >= map.brushSides.size())
					return std::nullopt;
				auto planenum = map.brushSides[s].planenum;
				if (planenum < 0 || static_cast<std::size_t>(planenum) >= map.planes.size())
					return std::nullopt;
				const auto& plane = map.planes[planenum];
				for (int axis = 0; axis < 3; ++axis)
				{
					if (plane.normal[axis] == 1.0)
						hi[axis] = std::min(hi[axis], plane.dist);
					else if (plane.normal[axis] == -1.0)
						lo[axis] = std::max(lo[axis], -plane.dist);
				}
			}
			for (int axis = 0; axis < 3; ++axis)
			{
				if (lo[axis] == -Unset || hi[axis] == Unset)
					return std::nullopt;
			}
			return partition::Bounds{lo, hi};
		}

		Brush BrushAt(const gmxbsp::Map& map, std::size_t index)
		{
			Brush brush;
			std::memcpy(&brush, map.stock[BrushesLump].data.data() + index * sizeof(Brush), sizeof(Brush));
			return brush;
		}

		/// Inside the sky walls around the core box: where the island has its own ground
		partition::Bounds InteriorOf(const gmxbsp::Map& map, const partition::Bounds& core, std::span<const std::uint32_t> sky)
		{
			auto inner = core;
			for (auto index : sky)
			{
				auto box = BoundsOf(map, BrushAt(map, index));
				if (!box)
					continue;
				for (int axis = 0; axis < 2; ++axis)
				{
					int other = 1 - axis;
					// a wall spans the inside along the other axis
					if (box->min[other] > inner.min[other] || box->max[other] < inner.max[other])
						continue;
					double centre = (core.min[axis] + core.max[axis]) * 0.5;
					if (box->min[axis] > centre)
						inner.max[axis] = std::min(inner.max[axis], box->min[axis]);
					else if (box->max[axis] < centre)
						inner.min[axis] = std::max(inner.min[axis], box->max[axis]);
				}
			}
			return inner;
		}

		std::vector<std::uint32_t> SkyBrushes(const gmxbsp::Map& map)
		{
			const auto& raw = map.stock[BrushesLump].data;
			std::vector<std::uint32_t> sky;
			for (std::size_t i = 0; i < raw.size() / sizeof(Brush); ++i)
			{
				auto brush = BrushAt(map, i);
				for (std::int32_t s = brush.firstSide; s < brush.firstSide + brush.sideCount; ++s)
				{
					if (s < 0 || static_cast<std::size_t>(s) >= map.brushSides.size())
						break;
					auto texinfo = map.brushSides[s].texinfo;
					if (texinfo >= 0 && static_cast<std::size_t>(texinfo) < map.texinfo.size() &&
						(map.texinfo[texinfo].flags & (SurfSky | SurfSky2d)))
					{
						sky.push_back(static_cast<std::uint32_t>(i));
						break;
					}
				}
			}
			return sky;
		}

		struct Current
		{
			std::atomic<std::shared_ptr<const World>> world;
		};

		Current& State()
		{
			static Current state;
			return state;
		}
	}

	std::expected<std::shared_ptr<World>, std::string> WorldOf(std::string_view mapName, const gmxbsp::Map& map)
	{
		auto settings = ParseKeyValueBlocks(TextOf(map.gmxLumps[WorldLump].data));
		const KeyValues* base = nullptr;
		for (const auto& block : settings)
		{
			if (block.Get("classname") == "gmx_world")
				base = &block;
		}
		if (!base)
			return std::unexpected("no gmx_world in the world lump");
		auto ground = GroundOf(*base);
		if (!ground)
			return std::unexpected(ground.error());

		auto world = std::make_shared<World>();
		world->map = std::string(mapName);
		world->core = {{map.coreMins[0], map.coreMins[1], map.coreMins[2]}, {map.coreMaxs[0], map.coreMaxs[1], map.coreMaxs[2]}};
		world->ground = std::move(*ground);
		world->skyBrushes = SkyBrushes(map);
		world->interior = InteriorOf(map, world->core, world->skyBrushes);
		world->brushCount = static_cast<std::uint32_t>(map.stock[BrushesLump].data.size() / sizeof(Brush));
		world->leafCount = static_cast<std::uint32_t>(map.leafs.size());
		auto entities = ParseKeyValueBlocks(TextOf(map.stock[0].data));
		world->skyLdr = SkyLightOf(entities, false);
		world->skyHdr = SkyLightOf(entities, true);
		return world;
	}

	std::shared_ptr<const World> CurrentWorld()
	{
		return State().world.load();
	}

	void SetCurrentWorld(std::shared_ptr<const World> world)
	{
		State().world.store(std::move(world));
	}
}
