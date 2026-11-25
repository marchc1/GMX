#include "gmx/lua/menu_status_patch.h"

#include "gmx/boot.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/module.h"
#include "gmx/version.h"

#include <format>
#include <optional>
#include <string_view>

namespace gmx::lua
{
	namespace
	{
		constexpr std::string_view MainMenuChunk = "menu/mainmenu.lua";

		// Puts the status in a line of its own inside the menu page's #version, so it takes its place and style.
		// The page can be built again, so it's put back every few seconds
		constexpr std::string_view StatusScript = R"lua(
local gmxStatus = "{}"
timer.Create( "gmx.status", 2, 0, function()
	if ( !IsValid( pnlMainMenu ) ) then return end
	pnlMainMenu:Call( [[(function() {{
		var version = document.getElementById( 'version' );
		if ( !version ) return;
		var line = document.getElementById( 'gmx-status' );
		if ( !line ) {{ line = document.createElement( 'div' ); line.id = 'gmx-status'; version.appendChild( line ); }}
		line.textContent = ']] .. gmxStatus .. [[';
	}})()]] )
end )
)lua";

		using LoadBufferFn = int (*)(void* L, const char* buffer, std::size_t size, const char* name, const char* mode);

		struct State
		{
			std::optional<Detour> detour;
			LoadBufferFn original = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		int LoadBufferHook(void* L, const char* buffer, std::size_t size, const char* name, const char* mode)
		{
			auto& state = Current();
			if (!name || !buffer || !std::string_view(name).ends_with(MainMenuChunk))
				return state.original(L, buffer, size, name, mode);

			auto status = MenuStatusText(CurrentBootStatus().failed);
			auto source = std::string(buffer, size) + "\n" + std::vformat(StatusScript, std::make_format_args(status));
			Log::Info("main menu: {}", status);
			return state.original(L, source.data(), source.size(), name, mode);
		}
	}

	std::string MenuStatusText(int failed)
	{
		if (failed == 0)
			return std::format("GMX: installed ({})", Version);
		return std::format("GMX: partly loaded, {} patch{} failed ({})", failed, failed == 1 ? "" : "es", Version);
	}

	std::expected<void, std::string> MenuStatusPatch::Apply(const ModuleImage& image)
	{
		auto* load = platform::FindExport(image, "luaL_loadbufferx");
		if (!load)
			return std::unexpected(std::format("{} doesn't export luaL_loadbufferx", image.name));
		auto detour = Detour::Create(load, reinterpret_cast<void*>(&LoadBufferHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto& state = Current();
		state.original = detour->Original<LoadBufferFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
