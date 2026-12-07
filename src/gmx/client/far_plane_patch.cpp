#include "gmx/client/far_plane_patch.h"

#include "gmx/client/client_binary.h"
#include "gmx/client/level_renderer.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <optional>

namespace gmx::client
{
	namespace
	{
		// IViewRender::GetZNear and GetZFar
		constexpr int GetZNearSlot = 27;
		constexpr int GetZFarSlot = 28;
		/// movss xmm0, [VIEW_NEARZ]; ret (client.dll 0x1802f3530 in 2026.12.03)
		constexpr const char* GetZNearPattern = "F3 0F 10 05 ?? ?? ?? ?? C3";
		constexpr const char* GetZFarPattern = "48 83 EC 38 48 8B 05 ?? ?? ?? ?? 48 8B 50 78 48 8D 48 78 48 85 D2";

		/// What the stock default works out to, in the same float maths: r_mapextents' 16,384 x sqrt(3)
		constexpr float StockFar = 16384.0f * 1.73205080757f;
		constexpr float WorldFar = 1048576.0f;
		/// The near plane is this share of the way to the nearest thing, at most
		constexpr double NearShare = 1.0 / 8.0;
		constexpr std::uint32_t InvalidHandle = 0xFFFFFFFF;

		using GetZFn = float (*)(void* self);
		using GetLocalPlayerFn = void* (*)();

		struct State
		{
			std::optional<Detour> nearDetour;
			std::optional<Detour> farDetour;
			GetZFn originalNear = nullptr;
			GetZFn originalFar = nullptr;
			ClientBinary binary;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// What's at the eye of a first person view isn't seen: the player's own body, a viewmodel, a weapon in hand
		bool Counted(void* entity, const partition::Bounds& bounds, const math::Vector3d& eye)
		{
			if (!entity || !platform::DerivesFrom(entity, "C_BaseEntity"))
				return true;
			if (platform::DerivesFrom(entity, "C_BaseViewModel"))
				return false;
			const auto& binary = Current().binary;
			std::uint32_t parent = InvalidHandle;
			std::memcpy(&parent, static_cast<const std::byte*>(entity) + binary.moveParent, sizeof(parent));
			if (parent != InvalidHandle && platform::DerivesFrom(entity, "C_BaseCombatWeapon"))
				return false;
			return entity != reinterpret_cast<GetLocalPlayerFn>(binary.getLocalPlayer)() || !partition::Contains(bounds, eye);
		}

		float GetZNearHook(void* self)
		{
			auto& state = Current();
			float near = state.originalNear(self);
			if (!level::CurrentLevel())
				return near;
			auto view = LastViewClearance();
			if (!view || view->distance * NearShare <= near)
				return near;
			float eye[3] = {view->eye.x, view->eye.y, view->eye.z};
			double nearest = engine::NearestElement(engine::ClientLists(), eye, view->distance, &Counted);
			return static_cast<float>(std::max(nearest * NearShare, static_cast<double>(near)));
		}

		float GetZFarHook(void* self)
		{
			float far = Current().originalFar(self);
			if (far != StockFar)
				return far;
			if (level::CurrentLevel())
				return WorldFar;
			return far;
		}

		std::expected<void, std::string> Hook(void* function, const char* expected, const char* name, void* replacement,
			std::optional<Detour>& detour, GetZFn& original)
		{
			auto pattern = Signature::Parse(expected);
			if (!pattern)
				return std::unexpected(pattern.error());
			if (!pattern->MatchesStartOf({reinterpret_cast<const std::byte*>(function), pattern->Size()}))
				return std::unexpected(std::format("CViewRender::{} doesn't look as expected", name));
			auto made = Detour::Create(function, replacement);
			if (!made)
				return std::unexpected(made.error());
			original = made->Original<GetZFn>();
			if (auto enabled = made->Enable(); !enabled)
				return enabled;
			detour = std::move(*made);
			return {};
		}
	}

	std::expected<void, std::string> FarPlanePatch::Apply(const ModuleImage& image)
	{
		auto binary = ClientBinary::Shared(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto vtable = platform::FindVTable(image, "CViewRender");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto& state = Current();
		state.binary = *binary;
		auto* nearFunction = reinterpret_cast<void*>((*vtable)[GetZNearSlot]);
		auto* farFunction = reinterpret_cast<void*>((*vtable)[GetZFarSlot]);
		if (auto hooked = Hook(farFunction, GetZFarPattern, "GetZFar", reinterpret_cast<void*>(&GetZFarHook), state.farDetour, state.originalFar);
			!hooked)
			return hooked;
		return Hook(nearFunction, GetZNearPattern, "GetZNear", reinterpret_cast<void*>(&GetZNearHook), state.nearDetour, state.originalNear);
	}
}
