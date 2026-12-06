#include "gmx/client/far_plane_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"
#include "gmx/world/world.h"

#include <algorithm>
#include <optional>

namespace gmx::client
{
	namespace
	{
		// IViewRender::GetZFar, after GetZNear
		constexpr int GetZFarSlot = 28;
		constexpr const char* GetZFarPattern = "48 83 EC 38 48 8B 05 ?? ?? ?? ?? 48 8B 50 78 48 8D 48 78 48 85 D2";

		/// What the stock default works out to, in the same float maths: r_mapextents' 16,384 x sqrt(3)
		constexpr float StockFar = 16384.0f * 1.73205080757f;
		constexpr float WorldFar = 1048576.0f;

		using GetZFarFn = float (*)(void* self);

		struct State
		{
			std::optional<Detour> detour;
			GetZFarFn original = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		float GetZFarHook(void* self)
		{
			float far = Current().original(self);
			if (far != StockFar)
				return far;
			// far cells reach a cell past the far range
			if (auto world = world::CurrentWorld())
				return std::max(WorldFar, static_cast<float>(world->farRange * 2.0));
			if (level::CurrentLevel())
				return WorldFar;
			return far;
		}
	}

	std::expected<void, std::string> FarPlanePatch::Apply(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CViewRender");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto function = (*vtable)[GetZFarSlot];
		auto pattern = Signature::Parse(GetZFarPattern);
		if (!pattern)
			return std::unexpected(pattern.error());
		if (!pattern->MatchesStartOf({reinterpret_cast<const std::byte*>(function), pattern->Size()}))
			return std::unexpected("CViewRender::GetZFar doesn't look as expected");

		auto& state = Current();
		auto detour = Detour::Create(reinterpret_cast<void*>(function), reinterpret_cast<void*>(&GetZFarHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<GetZFarFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
