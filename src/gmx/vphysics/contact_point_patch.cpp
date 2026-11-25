#include "gmx/vphysics/contact_point_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/ivp.h"

#include <array>
#include <format>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		// CPhysicsCollisionData::GetContactPoint: ConvertPositionToHL(event->contact_point_ws) through float 39.37
		constexpr const char* GetContactPointPattern =
			"F3 0F 10 0D ?? ?? ?? ?? 48 8B 41 08 0F 5A C9 0F 28 C1 F2 0F 59 48 08 F2 0F 59 40 10 66 0F 5A D0 66 0F 5A C1 "
			"F3 0F 11 52 04";
		// its event, starting with the contact point
		constexpr std::ptrdiff_t EventOffset = 0x8;

		// Lua calls to look in after one goes out
		constexpr int LuaCallsToLook = 4;

		using GetContactPointFn = void (*)(void* data, float* out);

		struct Recent
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		struct State
		{
			std::optional<Detour> detour;
			GetContactPointFn original = nullptr;
			// newest last
			std::array<Recent, 16> recent{};
			std::size_t count = 0;
			std::size_t next = 0;
			int fresh = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void GetContactPointHook(void* data, float* out)
		{
			auto& state = Current();
			state.original(data, out);
			auto* event = *reinterpret_cast<const double* const*>(static_cast<std::byte*>(data) + EventOffset);
			if (!event || !IsFarIvp(event))
				return;
			auto value = ToHlPosition({event[0], event[1], event[2]});
			state.recent[state.next] = {{out[0], out[1], out[2]}, value};
			state.next = (state.next + 1) % state.recent.size();
			state.count = std::min(state.count + 1, state.recent.size());
			state.fresh = LuaCallsToLook;
		}
	}

	std::optional<math::Vector3d> RecentContactPoint(const math::Vector3f& floats)
	{
		auto& state = Current();
		for (std::size_t i = 1; i <= state.count; ++i)
		{
			const auto& recent = state.recent[(state.next + state.recent.size() - i) % state.recent.size()];
			if (mirror::SameBits(recent.floats, floats))
				return recent.value;
		}
		return std::nullopt;
	}

	bool HasRecentContactPoints()
	{
		return Current().fresh > 0;
	}

	void AgeRecentContactPoints()
	{
		auto& state = Current();
		if (state.fresh > 0)
			--state.fresh;
	}

	std::expected<ContactPointSites, std::string> ContactPointSites::Locate(const ModuleImage& image)
	{
		auto pattern = Signature::Parse(GetContactPointPattern);
		if (!pattern)
			return std::unexpected(pattern.error());
		auto at = pattern->FindUnique(image.code);
		if (!at)
			return std::unexpected(std::format("CPhysicsCollisionData::GetContactPoint: {}", at.error()));
		return ContactPointSites{.getContactPoint = reinterpret_cast<std::uintptr_t>(image.code.data()) + *at};
	}

	std::expected<void, std::string> ContactPointPatch::Apply(const ModuleImage& image)
	{
		auto sites = ContactPointSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto detour = Detour::Create(reinterpret_cast<void*>(sites->getContactPoint), reinterpret_cast<void*>(&GetContactPointHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto& state = Current();
		state.original = detour->Original<GetContactPointFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
