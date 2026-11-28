#include "gmx/lua/coordinate_enums_patch.h"

#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/lua/lua_api.h"
#include "gmx/lua/userdata_patch.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"

#include <optional>

namespace gmx::lua
{
	namespace
	{
		// CLuaEnums: the game's enums go into a new Lua state here, MAX_EDICT_BITS among them
		constexpr int SetEnumsSlot = 2;
		constexpr const char* SetEnumsPattern = "48 8B C4 48 89 58 08 57 48 81 EC C0 00 00 00 0F 29 70 E8 48 8B CA";

		/// GMX's world reaches this far from the origin on every axis
		constexpr double WorldLimit = 8589934592.0;

		using SetEnumsFn = void (*)(void* self, void* luaInterface);

		struct State
		{
			std::optional<Detour> detour;
			SetEnumsFn original = nullptr;
			bool client = false;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void SetEnumsHook(void* self, void* luaInterface)
		{
			auto& state = Current();
			state.original(self, luaInterface);
			if (state.client && !engine::WideOrigins())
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
			Log::Info("{}lua: world limits set to +-{:.0f}", state.client ? "client " : "", WorldLimit);
		}
	}

	std::expected<void, std::string> CoordinateEnumsPatch::Apply(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CLuaEnums");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto function = (*vtable)[SetEnumsSlot];
		auto pattern = Signature::Parse(SetEnumsPattern);
		if (!pattern)
			return std::unexpected(pattern.error());
		if (!pattern->MatchesStartOf({reinterpret_cast<const std::byte*>(function), pattern->Size()}))
			return std::unexpected("CLuaEnums' enum setup doesn't look as expected");

		auto& state = Current();
		state.client = client_;
		auto detour = Detour::Create(reinterpret_cast<void*>(function), reinterpret_cast<void*>(&SetEnumsHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<SetEnumsFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
