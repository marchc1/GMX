#include "gmx/world/sea.h"

#include "gmx/world/boxes.h"

#include <algorithm>
#include <format>

namespace gmx::world
{
	namespace
	{
		constexpr const char* Hidden = "tools/toolsnodraw";
	}

	Occupancy SeaGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		if (region.max.z <= settings_.height - settings_.depth || region.min.z >= settings_.height)
			return Occupancy::Empty;
		return Occupancy::Maybe;
	}

	void SeaGenerator::Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads&, ChunkContent& content) const
	{
		auto box = request.bounds;
		box.min.z = std::max(box.min.z, settings_.height - settings_.depth);
		box.max.z = std::min(box.max.z, settings_.height);
		if (box.min.z >= box.max.z)
			return;
		std::vector<partition::Bounds> holes;
		for (const auto& stamp : stamps)
		{
			if (stamp.kind == Stamp::Kind::Clear)
				holes.push_back(stamp.region);
		}
		BrushSide top;
		top.material = settings_.material;
		top.u = settings_.u;
		top.v = settings_.v;
		for (const auto& piece : SubtractAll({box}, holes))
		{
			auto brush = BoxBrush(piece, top, Hidden);
			brush.contents = ContentsWater;
			brush.surfaceProp = "water";
			brush.underside = settings_.underside;
			// only a piece reaching the surface shows it
			if (piece.max.z < settings_.height)
			{
				for (auto& side : brush.sides)
					side.material = Hidden;
			}
			content.brushes.push_back(std::move(brush));
		}
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeSeaGenerator(const KeyValues& settings, const GeneratorContext&)
	{
		SeaGenerator::Settings made;
		auto material = settings.Get("material");
		if (!material || material->empty())
			return std::unexpected("needs a material");
		made.material = std::string(*material);
		made.underside = std::string(settings.Get("underside").value_or(""));
		if (auto height = settings.Number("height"))
			made.height = *height;
		if (auto depth = settings.Number("depth"))
			made.depth = *depth;
		if (!(made.depth > 0.0))
			return std::unexpected("depth must be above 0");
		for (auto [key, axis] : {std::pair{"uaxis", &made.u}, std::pair{"vaxis", &made.v}})
		{
			auto text = settings.Get(key);
			if (!text)
				continue;
			auto parsed = TextureAxis::Parse(*text);
			if (!parsed)
				return std::unexpected(std::format("{} \"{}\" isn't \"[x y z shift] scale\"", key, *text));
			*axis = *parsed;
		}
		return std::make_unique<SeaGenerator>(std::move(made));
	}
}
