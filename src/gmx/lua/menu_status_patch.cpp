#include "gmx/lua/menu_status_patch.h"

#include "gmx/boot.h"
#include "gmx/client/vgui_status.h"
#include "gmx/log.h"
#include "gmx/lua/chunk_loader.h"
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

		std::optional<std::string> MenuRewriter(lua_State*, std::string_view chunk, std::string_view source)
		{
			if (!chunk.ends_with(MainMenuChunk))
				return std::nullopt;
			auto status = MenuStatusText(CurrentBootStatus().failed);
			Log::Info("main menu: {}", status);
#if defined(_WIN32)
			// GameUI is up by now
			client::InstallVguiStatus();
#endif
			return std::string(source) + "\n" + std::vformat(StatusScript, std::make_format_args(status));
		}
	}

	std::string MenuStatusText(int failed)
	{
		if (failed == 0)
			return std::format("GMX: installed ({})", Version);
		return std::format("GMX: partly loaded, {} patch{} failed ({})", failed, failed == 1 ? "" : "es", Version);
	}

	std::expected<void, std::string> MenuStatusPatch::Apply(const ModuleImage&)
	{
		AddChunkRewriter(&MenuRewriter);
		return {};
	}
}
