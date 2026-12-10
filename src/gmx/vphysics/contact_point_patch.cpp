#include "gmx/vphysics/contact_point_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/client_world.h"
#include "gmx/vphysics/contact_point_sites.h"
#include "gmx/vphysics/ivp.h"

#include <array>
#include <format>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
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
			/// sites::CollisionDataEvent
			std::ptrdiff_t eventOffset = 0;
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
			auto* event = *reinterpret_cast<const double* const*>(static_cast<std::byte*>(data) + state.eventOffset);
			if (!event)
				return;
			// the client's collisions are simulated outside the server's scope, and its code is relative to its frame
			if (auto frame = ClientWorldFrame(); frame && !engine::InServerScope() && !FromVPhysics(GMX_CALLER()))
			{
				auto relative = mirror::Narrow(ToHlPosition({event[0], event[1], event[2]}) - *frame);
				out[0] = relative.x;
				out[1] = relative.y;
				out[2] = relative.z;
				return;
			}
			if (!IsFarIvp(event))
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
		auto getContactPoint = sites::GetContactPoint.Resolve(image);
		if (!getContactPoint)
			return std::unexpected(getContactPoint.error());
		return ContactPointSites{.getContactPoint = getContactPoint->Address()};
	}

	std::expected<void, std::string> ContactPointPatch::Apply(const ModuleImage& image)
	{
		auto found = ContactPointSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto eventOffset = sites::CollisionDataEvent.Get();
		if (!eventOffset)
			return std::unexpected(eventOffset.error());
		auto detour = Detour::Create(reinterpret_cast<void*>(found->getContactPoint), reinterpret_cast<void*>(&GetContactPointHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto& state = Current();
		state.original = detour->Original<GetContactPointFn>();
		state.eventOffset = *eventOffset;
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
