#pragma once

#include "gmx/patching/patch.h"

#include <expected>
#include <string>

// GMod refuses entity positions past k_flMaxEntityPosCoord (16384): Lua and engine setters ignore them past 8x,
// and its physics check removes props whose physics object goes past 1x.
// This moves that limit out past the target distance, keeping the checks themselves (they still catch NaN and garbage)

namespace gmx::server
{
	inline constexpr float StockMaxEntityPosCoord = 16384.0f;

	/// 2^34. Setters then take up to 2^37, which IVP can still jump to (its hull manager breaks past 1e10 m of travel)
	inline constexpr float MaxEntityPosCoord = 17179869184.0f;

	struct CoordLimitSites
	{
		/// k_flMaxEntityPosCoord, a writable float
		float* maxEntityPosCoord = nullptr;

		static std::expected<CoordLimitSites, std::string> Locate(const ModuleImage& image);
	};

	class CoordLimitPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server coord limit"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
