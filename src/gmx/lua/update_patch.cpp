#include "gmx/lua/update_patch.h"

#include "gmx/engine/handshake_patch.h"
#include "gmx/log.h"
#include "gmx/lua/chunk_loader.h"
#include "gmx/lua/lua_api.h"
#include "gmx/platform/process.h"
#include "gmx/update/self_update.h"
#include "gmx/version.h"

#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace gmx::lua
{
	namespace
	{
		constexpr std::string_view MainMenuChunk = "menu/mainmenu.lua";
		constexpr std::string_view ServerInitChunk = "lua/includes/init.lua";

		// The menu's prompt, and gmx_update
		constexpr std::string_view MenuScript = R"lua(
local gmxRelease = {}
local gmxRepository = "{}"
local gmxPrompt
local function GMXUpdatePrompt( text )
	if ( IsValid( gmxPrompt ) ) then return end
	local frame = vgui.Create( "DFrame" )
	frame:SetTitle( "GMX" )
	frame:SetSize( 440, 160 )
	frame:Center()
	local label = vgui.Create( "DLabel", frame )
	label:SetPos( 16, 36 )
	label:SetSize( 408, 72 )
	label:SetWrap( true )
	label:SetContentAlignment( 7 )
	label:SetText( text )
	local update = vgui.Create( "DButton", frame )
	update:SetText( "Update" )
	update:SetSize( 100, 28 )
	update:SetPos( 440 - 16 - 208, 160 - 16 - 28 )
	update.DoClick = function() frame:Close() RunConsoleCommand( "gmx_update" ) end
	local cancel = vgui.Create( "DButton", frame )
	cancel:SetText( "Cancel" )
	cancel:SetSize( 100, 28 )
	cancel:SetPos( 440 - 16 - 100, 160 - 16 - 28 )
	cancel.DoClick = function() frame:Close() end
	frame:MakePopup()
	gmxPrompt = frame
end
concommand.Add( "gmx_update", function()
	local ok, problem = GMX_Update()
	if ( !ok ) then
		print( "GMX: " .. tostring( problem ) )
		return
	end
	RunGameUICommand( "quit" )
end )
if ( gmxRelease > 0 ) then
	timer.Simple( 5, function()
		http.Fetch( "https://api.github.com/repos/" .. gmxRepository .. "/releases/latest", function( body, _, _, code )
			if ( code != 200 ) then return end
			local release = util.JSONToTable( body )
			local latest = release && tonumber( string.match( release.tag_name or "", "^(%d+)$" ) or "" )
			if ( latest && latest > gmxRelease ) then
				GMXUpdatePrompt( "GMX " .. latest .. " is out. You have " .. gmxRelease .. ".\n\nUpdate now? The game closes, updates and starts again." )
			end
		end )
	end )
	timer.Create( "gmx.newer_server", 1, 0, function()
		local network = GMX_NewerServerNetwork()
		if ( network > 0 ) then
			GMXUpdatePrompt( "That server needs a newer GMX (network " .. network .. ").\n\nUpdate now? The game closes, updates and starts again." )
		end
	end )
end
)lua";

		// A dedicated server's console message, and gmx_update from its console
		constexpr std::string_view ServerScript = R"lua(
if ( SERVER && game.IsDedicated() && GMX_Update ) then
	local gmxRelease = {}
	local gmxRepository = "{}"
	concommand.Add( "gmx_update", function( ply )
		if ( IsValid( ply ) ) then return end
		local ok, problem = GMX_Update()
		if ( !ok ) then
			MsgC( Color( 255, 120, 90 ), "GMX: " .. tostring( problem ) .. "\n" )
			return
		end
		MsgC( Color( 110, 190, 90 ), "GMX: the updater has started. The server stops now; start it again once the update is done.\n" )
	end )
	if ( gmxRelease > 0 ) then
		timer.Simple( 10, function()
			http.Fetch( "https://api.github.com/repos/" .. gmxRepository .. "/releases/latest", function( body, _, _, code )
				if ( code != 200 ) then return end
				local release = util.JSONToTable( body )
				local latest = release && tonumber( string.match( release.tag_name or "", "^(%d+)$" ) or "" )
				if ( latest && latest > gmxRelease ) then
					MsgC( Color( 255, 200, 80 ), "GMX " .. latest .. " is out (this server has " .. gmxRelease .. "). Run gmx_update in this console to update: the server stops, and is started again by whatever starts it.\n" )
				end
			end )
		end )
	end
end
)lua";

		struct State
		{
			std::optional<Api> api;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// GMX_Update(): true, or false and why not
		int Update(lua_State* L)
		{
			auto& api = *Current().api;
			auto started = update::StartUpdater();
			// a dedicated server closes itself: its Lua can't
			if (started && platform::IsDedicatedServer())
				started = update::QuitServer();
			if (started)
			{
				api.pushboolean(L, 1);
				return 1;
			}
			Log::Error("updater: {}", started.error());
			api.pushboolean(L, 0);
			api.pushstring(L, started.error().c_str());
			return 2;
		}

		/// GMX_NewerServerNetwork(): the network version of a server that turned us away for being newer, once, else 0
		int NewerServerNetwork(lua_State* L)
		{
			Current().api->pushnumber(L, static_cast<double>(engine::TakeNewerServerNetwork()));
			return 1;
		}

		bool IsChunk(std::string_view chunk, std::string_view file)
		{
			if (!chunk.ends_with(file))
				return false;
			if (chunk.size() == file.size())
				return true;
			auto before = chunk[chunk.size() - file.size() - 1];
			return before == '/' || before == '\\' || before == '@';
		}

		void Push(lua_State* L, CFunction function, const char* name)
		{
			auto& api = *Current().api;
			api.pushcclosure(L, function, 0);
			api.setfield(L, GlobalsIndex, name);
		}

		std::optional<std::string> UpdateRewriter(lua_State* L, std::string_view chunk, std::string_view source)
		{
			if (!Current().api)
				return std::nullopt;
			if (chunk.ends_with(MainMenuChunk))
			{
				Push(L, &Update, "GMX_Update");
				Push(L, &NewerServerNetwork, "GMX_NewerServerNetwork");
				return std::string(source) + "\n" + std::vformat(MenuScript, std::make_format_args(Release, Repository));
			}
			if (platform::IsDedicatedServer() && IsChunk(chunk, ServerInitChunk))
			{
				Push(L, &Update, "GMX_Update");
				return std::string(source) + "\n" + std::vformat(ServerScript, std::make_format_args(Release, Repository));
			}
			return std::nullopt;
		}
	}

	std::expected<void, std::string> UpdatePatch::Apply(const ModuleImage& image)
	{
		auto api = Api::Load(image);
		if (!api)
			return std::unexpected(api.error());
		Current().api = *api;
		AddChunkRewriter(&UpdateRewriter);
		return {};
	}
}
