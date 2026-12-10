#pragma once

#include "gmx/patching/patch.h"

// Lua always speaks world space. When C++ that works in a query frame (a far player's movement) calls into Lua,
// the frame is set aside for as long as Lua runs.
// The game has the server's Lua and the client's (and the menu's) in one process: a call into the server's runs in a
// ServerScope (engine/double_queries.h), any other outside one

namespace gmx::lua
{
	struct lua_State;

	/// lua_pcall without setting the frame aside, for C++ that calls Lua's C functions in a frame on purpose
	int PCallInFrame(lua_State* L, int arguments, int results);

	/// Told when a call into Lua starts (true) and ends (false), with its argument count, the results it asks for, and
	/// on the way out how it went (0 is fine, else the error is on top)
	using CallObserver = void (*)(bool entering, lua_State* L, int arguments, int results, int status);
	/// One per realm: the server's is only told about calls into the server's Lua
	void SetServerCallObserver(CallObserver observer);
	void SetClientCallObserver(CallObserver observer);

	/// The server's main lua_State, once its classes are in; null when there's none. On the dedicated server every
	/// state is the server's
	void SetServerLuaState(lua_State* L);

	class LuaCallsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua calls in world space"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
