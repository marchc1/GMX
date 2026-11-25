#include "gmx/lua/menu_status_patch.h"

#include "gmx/boot.h"
#include "gmx/engine/handshake_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/lua/lua_api.h"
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
		constexpr std::string_view LoadingChunk = "menu/loading.lua";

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

		// Over the loading screen, bottom left: what the server is, from GMX_ServerState. PANEL is loading.lua's own
		constexpr std::string_view LoadingScript = R"lua(
local gmxPaintOver = PANEL.PaintOver
local gmxText = { checking = "Checking the server for GMX...", gmx = "GMX server", stock = "Stock server: GMX stays off" }
local gmxColour = { checking = Color( 200, 200, 200 ), gmx = Color( 110, 190, 90 ), stock = Color( 225, 160, 75 ) }
function PANEL:PaintOver( w, h )
	if ( gmxPaintOver ) then gmxPaintOver( self, w, h ) end
	if ( !GMX_ServerState ) then return end
	local state = GMX_ServerState()
	local text = gmxText[ state ]
	if ( !text ) then return end
	surface.SetFont( "DermaDefaultBold" )
	local tw, th = surface.GetTextSize( text )
	draw.RoundedBox( 4, 16, h - th - 28, tw + 16, th + 12, Color( 0, 0, 0, 200 ) )
	surface.SetTextColor( gmxColour[ state ] )
	surface.SetTextPos( 24, h - th - 22 )
	surface.DrawText( text )
end
)lua";

		using LoadBufferFn = int (*)(void* L, const char* buffer, std::size_t size, const char* name, const char* mode);

		struct State
		{
			std::optional<Detour> detour;
			LoadBufferFn original = nullptr;
			std::optional<Api> api;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// GMX_ServerState(): "checking", "gmx", "stock", or "" when not connecting to a remote server
		int ServerState(lua_State* L)
		{
			const char* kind = "";
			switch (engine::CurrentServer().kind)
			{
			case engine::ServerKind::Checking:
				kind = "checking";
				break;
			case engine::ServerKind::Gmx:
				kind = "gmx";
				break;
			case engine::ServerKind::Stock:
				kind = "stock";
				break;
			default:
				break;
			}
			Current().api->pushstring(L, kind);
			return 1;
		}

		int LoadWith(void* L, const char* buffer, std::size_t size, const char* name, const char* mode, std::string_view script)
		{
			auto source = std::string(buffer, size) + "\n" + std::string(script);
			return Current().original(L, source.data(), source.size(), name, mode);
		}

		int LoadBufferHook(void* L, const char* buffer, std::size_t size, const char* name, const char* mode)
		{
			auto& state = Current();
			if (!name || !buffer)
				return state.original(L, buffer, size, name, mode);
			std::string_view chunk(name);

			if (chunk.ends_with(MainMenuChunk))
			{
				auto status = MenuStatusText(CurrentBootStatus().failed);
				Log::Info("main menu: {}", status);
				return LoadWith(L, buffer, size, name, mode, std::vformat(StatusScript, std::make_format_args(status)));
			}
			if (chunk.ends_with(LoadingChunk) && state.api)
			{
				auto* lua = static_cast<lua_State*>(L);
				state.api->pushcclosure(lua, &ServerState, 0);
				state.api->setfield(lua, GlobalsIndex, "GMX_ServerState");
				Log::Info("loading screen: shows the server's kind");
				return LoadWith(L, buffer, size, name, mode, LoadingScript);
			}
			return state.original(L, buffer, size, name, mode);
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
		auto api = Api::Load(image);
		if (!api)
			return std::unexpected(api.error());
		auto* load = platform::FindExport(image, "luaL_loadbufferx");
		if (!load)
			return std::unexpected(std::format("{} doesn't export luaL_loadbufferx", image.name));
		auto detour = Detour::Create(load, reinterpret_cast<void*>(&LoadBufferHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto& state = Current();
		state.api = *api;
		state.original = detour->Original<LoadBufferFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
