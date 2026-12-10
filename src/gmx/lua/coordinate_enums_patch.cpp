#include "gmx/lua/coordinate_enums_patch.h"

#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/lua/coordinate_enums_sites.h"
#include "gmx/lua/lua_api.h"
#include "gmx/lua/userdata_patch.h"

#include <optional>

namespace gmx::lua
{
	namespace
	{
		/// GMX's world reaches this far from the origin on every axis
		constexpr double WorldLimit = 8589934592.0;

		using SetEnumsFn = void (*)(void* self, void* luaInterface);

		struct State
		{
			std::optional<Detour> detour;
			SetEnumsFn original = nullptr;
		};

		/// One per realm: the game has both
		template <bool Client>
		State& Current()
		{
			static State state;
			return state;
		}

		template <bool Client>
		void SetEnumsHook(void* self, void* luaInterface)
		{
			auto& state = Current<Client>();
			state.original(self, luaInterface);
			if (Client && !engine::WideOrigins())
				return;
			const auto* api = LoadedApi();
			auto* L = StateOf(luaInterface);
			if (!api || !L)
				return;
			for (auto [name, value] : {std::pair{"MIN_COORD_FLOAT", -WorldLimit}, std::pair{"MAX_COORD_FLOAT", WorldLimit},
					 std::pair{"MIN_COORD_INTEGER", -WorldLimit}, std::pair{"MAX_COORD_INTEGER", WorldLimit}})
			{
				api->pushnumber(L, value);
				api->setfield(L, GlobalsIndex, name);
			}
			Log::Info("{}lua: world limits set to +-{:.0f}", Client ? "client " : "", WorldLimit);
		}

		template <bool Client>
		std::expected<void, std::string> Hook(std::uintptr_t function)
		{
			auto& state = Current<Client>();
			auto detour = Detour::Create(reinterpret_cast<void*>(function), reinterpret_cast<void*>(&SetEnumsHook<Client>));
			if (!detour)
				return std::unexpected(detour.error());
			state.original = detour->Original<SetEnumsFn>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detour = std::move(*detour);
			return {};
		}
	}

	std::expected<void, std::string> CoordinateEnumsPatch::Apply(const ModuleImage& image)
	{
		auto found = sites::SetEnums.Resolve(image);
		if (!found)
			return std::unexpected(found.error());

		return client_ ? Hook<true>(found->Address()) : Hook<false>(found->Address());
	}
}
