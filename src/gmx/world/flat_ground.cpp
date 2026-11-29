#include "gmx/world/flat_ground.h"

#include "gmx/world/boxes.h"
#include "gmx/world/keyvalue_text.h"

#include <algorithm>
#include <format>

namespace gmx::world
{
	namespace
	{
		/// DIST_EPSILON: how far short of a brush the engine stops a trace
		constexpr double StopShort = 0.03125;
		constexpr const char* NoDraw = "tools/toolsnodraw";
	}

	std::optional<TextureAxis> TextureAxis::Parse(std::string_view text)
	{
		auto numbers = NumbersIn(text);
		if (numbers.size() != 5 || numbers[4] == 0.0)
			return std::nullopt;
		return TextureAxis{{numbers[0], numbers[1], numbers[2]}, numbers[3], numbers[4]};
	}

	// The engine's box against one brush plane (CM_ClipBoxToBrush), for the plane z = height with solid below
	GroundHit FlatGround::Trace(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const
	{
		GroundHit hit;
		hit.distance = surface_.height;
		double d1 = start.z - extents.z - surface_.height;
		double d2 = start.z + delta.z - extents.z - surface_.height;
		if (d1 < 0.0)
		{
			hit.startSolid = true;
			if (d2 < 0.0)
			{
				hit.allSolid = true;
				hit.fraction = 0.0;
			}
			return hit;
		}
		if (d2 >= StopShort || d2 >= d1)
			return hit;
		hit.fraction = std::max(0.0, (d1 - StopShort) / (d1 - d2));
		return hit;
	}

	bool FlatGround::Solid(const math::Vector3d& point) const
	{
		return point.z < surface_.height;
	}

	std::optional<GroundSurface> FlatGround::SurfaceIn(const math::Vector3d& lo, const math::Vector3d& hi) const
	{
		if (surface_.height < lo.z || surface_.height > hi.z)
			return std::nullopt;
		return surface_;
	}

	Occupancy FlatGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		double height = ground_.Surface().height;
		if (region.max.z <= height)
			return Occupancy::Full;
		if (region.min.z >= height)
			return Occupancy::Empty;
		return Occupancy::Maybe;
	}

	void FlatGenerator::Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads&,
		ChunkContent& content) const
	{
		const auto& surface = ground_.Surface();
		std::vector<partition::Bounds> cleared;
		std::vector<partition::Bounds> flattened;
		for (const auto& stamp : stamps)
		{
			auto inside = Intersection(stamp.region, request.bounds);
			if (!inside)
				continue;
			cleared.push_back(*inside);
			if (stamp.kind == Stamp::Kind::Flatten)
				flattened.push_back(*inside);
		}

		BrushSide top;
		top.material = surface.material;
		top.u = surface.u;
		top.v = surface.v;
		BrushSide hidden;
		hidden.material = NoDraw;
		auto add = [&](const partition::Bounds& box, double groundAt) {
			auto brush = BoxBrush(box, box.max.z == groundAt ? top : hidden, NoDraw);
			brush.surfaceProp = surface.surfaceProp;
			content.brushes.push_back(std::move(brush));
		};
		auto ground = [&](partition::Bounds box, double height) -> std::optional<partition::Bounds> {
			box.max.z = std::min(box.max.z, height);
			if (box.max.z <= box.min.z)
				return std::nullopt;
			return box;
		};

		if (auto slab = ground(request.bounds, surface.height))
		{
			for (const auto& piece : SubtractAll({*slab}, cleared))
				add(piece, surface.height);
		}
		// flatten stamps keep their own height, under any clear stamp, and the first one wins where they overlap
		std::vector<partition::Bounds> taken;
		for (const auto& stamp : stamps)
		{
			if (stamp.kind != Stamp::Kind::Flatten)
				continue;
			auto inside = Intersection(stamp.region, request.bounds);
			if (!inside)
				continue;
			auto slab = ground(*inside, stamp.height);
			if (!slab)
				continue;
			std::vector<partition::Bounds> holes = taken;
			for (const auto& other : stamps)
			{
				if (other.kind == Stamp::Kind::Clear)
					holes.push_back(other.region);
			}
			for (const auto& piece : SubtractAll({*slab}, holes))
				add(piece, stamp.height);
			taken.push_back(*inside);
		}
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeFlatGenerator(const KeyValues& settings, const GeneratorContext&)
	{
		auto height = settings.Number("height");
		if (!height)
			return std::unexpected("needs a height");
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
				return std::unexpected(std::format("{} \"{}\" isn't \"[x y z shift] scale\"", key, *text));
			*axis = *parsed;
		}
		return std::make_unique<FlatGenerator>(std::move(surface));
	}
}
