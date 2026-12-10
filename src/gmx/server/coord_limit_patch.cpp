#include "gmx/server/coord_limit_patch.h"

#include "gmx/activation.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/server/coord_limit_sites.h"

#include <format>
#include <vector>

namespace gmx::server
{
	namespace
	{
		constexpr float SetterScale = 8.0f;
	}

	std::expected<CoordLimitSites, std::string> CoordLimitSites::Locate(const ModuleImage& image)
	{
		auto pattern = sites::SetPosLimitPattern.Get();
		if (!pattern)
			return std::unexpected(pattern.error());
		std::vector<Signature> signatures;
		auto first = Signature::Parse(*pattern);
		if (!first)
			return std::unexpected(first.error());
		signatures.push_back(std::move(*first));
		// only some builds have a second form
		if (auto other = sites::OtherSetPosLimitPattern.Get())
		{
			auto parsed = Signature::Parse(*other);
			if (!parsed)
				return std::unexpected(parsed.error());
			signatures.push_back(std::move(*parsed));
		}

		// Entity:SetPos and Vehicle:SetPos, which have to agree
		float* limit = nullptr;
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		for (const auto& signature : signatures)
		for (auto offset : signature.FindAll(image.code))
		{
			auto at = code + offset;
			auto limitAt = signature.Read(at, "limit");
			auto scaleAt = signature.Read(at, "scale");
			if (!limitAt || !scaleAt)
				return std::unexpected(!limitAt ? limitAt.error() : scaleAt.error());
			auto found = reinterpret_cast<float*>(static_cast<std::uintptr_t>(*limitAt));
			auto scale = ReadAt<float>(static_cast<std::uintptr_t>(*scaleAt));
			if (scale != SetterScale)
				return std::unexpected(std::format("SetPos scales its limit by {}, expected {}", scale, SetterScale));
			if (limit && found != limit)
				return std::unexpected("SetPos range checks use different limits");
			limit = found;
		}

		if (!limit)
			return std::unexpected("no SetPos range check");
		return CoordLimitSites{.maxEntityPosCoord = limit};
	}

	std::expected<void, std::string> CoordLimitPatch::Apply(const ModuleImage& image)
	{
		auto found = CoordLimitSites::Locate(image);
		if (!found)
			return std::unexpected(std::format("k_flMaxEntityPosCoord: {}", found.error()));

		auto& limit = *found->maxEntityPosCoord;
		if (limit != StockMaxEntityPosCoord)
			return std::unexpected(std::format("k_flMaxEntityPosCoord is {}, expected {}", limit, StockMaxEntityPosCoord));

		// .data
		OnGmxSwitch([at = &limit](bool on) { *at = on ? MaxEntityPosCoord : StockMaxEntityPosCoord; });
		return {};
	}
}
