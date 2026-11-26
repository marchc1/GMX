#include "gmx/server/coord_limit_patch.h"

#include "gmx/activation.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <format>

namespace gmx::server
{
	namespace
	{
		// The Lua SetPos range check: limit * 8 against the new position's x
		constexpr const char* SetPosLimitPattern = "F3 0F 10 05 ?? ?? ?? ?? 48 8B F8 F3 0F 59 05 ?? ?? ?? ?? F3 0F 10 18";
		constexpr std::size_t LimitDisplacement = 4;
		constexpr std::size_t ScaleDisplacement = 15;
		constexpr float SetterScale = 8.0f;
	}

	std::expected<CoordLimitSites, std::string> CoordLimitSites::Locate(const ModuleImage& image)
	{
		auto signature = Signature::Parse(SetPosLimitPattern);
		if (!signature)
			return std::unexpected(signature.error());

		// Entity:SetPos and Vehicle:SetPos, which have to agree
		float* limit = nullptr;
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		for (auto offset : signature->FindAll(image.code))
		{
			auto at = code + offset;
			auto found = reinterpret_cast<float*>(RelativeTarget(at + LimitDisplacement));
			auto scale = ReadAt<float>(RelativeTarget(at + ScaleDisplacement));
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
		auto sites = CoordLimitSites::Locate(image);
		if (!sites)
			return std::unexpected(std::format("k_flMaxEntityPosCoord: {}", sites.error()));

		auto& limit = *sites->maxEntityPosCoord;
		if (limit != StockMaxEntityPosCoord)
			return std::unexpected(std::format("k_flMaxEntityPosCoord is {}, expected {}", limit, StockMaxEntityPosCoord));

		// .data
		OnGmxSwitch([at = &limit](bool on) { *at = on ? MaxEntityPosCoord : StockMaxEntityPosCoord; });
		return {};
	}
}
