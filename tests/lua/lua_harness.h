#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/lua/userdata.h"
#include "gmx/platform/windows/pe_image.h"

#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <windows.h>

// The game's own lua_shared.dll in the test process, with a Lua state set up the way GMod sets up its metatables

namespace gmx::tests
{
	class LuaHarness
	{
	public:
		/// Nothing when the game isn't installed
		static std::optional<LuaHarness> Create()
		{
			auto bin = std::filesystem::path(GMX_GAME_BIN_DIR);
			auto path = bin / "../../garrysmod/bin/win64/lua_shared.dll";
			if (!std::filesystem::exists(path))
				return std::nullopt;

			SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
			AddDllDirectory(std::filesystem::absolute(bin).c_str());
			auto module = LoadLibraryExW(std::filesystem::absolute(path).c_str(), nullptr,
				LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
			if (!module)
				return std::nullopt;

			auto api = lua::Api::Load(platform::windows::ImageFromBase(module, "lua_shared.dll"));
			if (!api)
				return std::nullopt;
			lua::SetLoadedApi(*api);

			LuaHarness harness(*api);
			harness.L_ = api->newstate();
			api->openlibs(harness.L_);
			// GMod's debug.getregistry() hands out an empty table, so from C
			harness.AddMetatable("Vector", lua::TypeVector);
			harness.AddMetatable("Angle", lua::TypeAngle);
			harness.AddMetatable("VMatrix", lua::TypeMatrix);
			// GMod's VMatrix finds its methods in itself
			api->getfield(harness.L_, lua::RegistryIndex, "VMatrix");
			api->pushvalue(harness.L_, -1);
			api->setfield(harness.L_, -2, "__index");
			api->settop(harness.L_, -2);
			harness.setupError_ = harness.Run("Vector = function() error('no vector library') end");
			api->pushcclosure(harness.L_, &NewAngle, 0);
			api->setfield(harness.L_, lua::GlobalsIndex, "Angle");
			return harness;
		}

		~LuaHarness()
		{
			if (L_)
				api_.close(L_);
		}

		LuaHarness(LuaHarness&& other) noexcept
			: api_(other.api_), L_(std::exchange(other.L_, nullptr)), setupError_(std::move(other.setupError_))
		{
		}
		LuaHarness(const LuaHarness&) = delete;
		LuaHarness& operator=(const LuaHarness&) = delete;
		LuaHarness& operator=(LuaHarness&&) = delete;

		/// Empty when it ran, else the error
		std::string Run(const char* code)
		{
			if (api_.loadstring(L_, code) != 0 || api_.pcall(L_, 0, 0, 0) != 0)
			{
				std::string error = api_.tolstring(L_, -1, nullptr);
				api_.settop(L_, 0);
				return error.empty() ? "error" : error;
			}
			return {};
		}

		const lua::Api& Api() const { return api_; }
		const std::string& SetupError() const { return setupError_; }
		lua::lua_State* State() const { return L_; }

	private:
		explicit LuaHarness(const lua::Api& api) : api_(api) {}

		void AddMetatable(const char* name, std::uint8_t type)
		{
			api_.createtable(L_, 0, 2);
			api_.pushnumber(L_, type);
			api_.setfield(L_, -2, "MetaID");
			api_.pushstring(L_, name);
			api_.setfield(L_, -2, "MetaName");
			api_.setfield(L_, lua::RegistryIndex, name);
		}

		/// Angle(p, y, r) laid out like GMod's: value pointer, type 11, then the floats
		static int NewAngle(lua::lua_State* L)
		{
			const auto& api = *lua::LoadedApi();
			float angle[3] = {
				static_cast<float>(api.tonumber(L, 1)),
				static_cast<float>(api.tonumber(L, 2)),
				static_cast<float>(api.tonumber(L, 3)),
			};
			auto userdata = static_cast<std::byte*>(api.newuserdata(L, lua::StockVectorSize));
			auto value = userdata + lua::InlineValueOffset;
			std::memcpy(userdata + lua::ValueOffset, &value, sizeof(value));
			userdata[lua::TypeOffset] = static_cast<std::byte>(lua::TypeAngle);
			std::memcpy(value, angle, sizeof(angle));
			api.getfield(L, lua::RegistryIndex, "Angle");
			api.setmetatable(L, -2);
			return 1;
		}

		lua::Api api_;
		lua::lua_State* L_ = nullptr;
		std::string setupError_;
	};
}
