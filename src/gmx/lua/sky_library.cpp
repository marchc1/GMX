#include "gmx/lua/sky_library.h"

#include <utility>

namespace gmx::lua
{
	namespace
	{
		const Api* api_ = nullptr;
		const SkyHooks* hooks_ = nullptr;

		const Api& L_()
		{
			return *api_;
		}

		void PushColour(lua_State* L, const math::Vector3d& colour, double brightness)
		{
			const auto& api = L_();
			api.createtable(L, 4, 0);
			const double values[] = {colour.x, colour.y, colour.z, brightness};
			for (int i = 0; i < 4; ++i)
			{
				api.pushnumber(L, values[i]);
				api.rawseti(L, -2, i + 1);
			}
		}

		/// The number at t[key], if it's one
		std::optional<double> NumberField(lua_State* L, int table, const char* key)
		{
			const auto& api = L_();
			api.getfield(L, table, key);
			std::optional<double> value;
			if (api.type(L, -1) == Number)
				value = api.tonumber(L, -1);
			api.settop(L, -2);
			return value;
		}

		/// A { r, g, b, brightness } at t[key], into colour and brightness where it has them
		void ColourField(lua_State* L, int table, const char* key, math::Vector3d& colour, double& brightness)
		{
			const auto& api = L_();
			api.getfield(L, table, key);
			if (api.type(L, -1) == Table)
			{
				int at = api.gettop(L);
				double values[] = {colour.x, colour.y, colour.z, brightness};
				for (int i = 0; i < 4; ++i)
				{
					api.pushnumber(L, i + 1);
					api.rawget(L, at);
					if (api.type(L, -1) == Number)
						values[i] = api.tonumber(L, -1);
					api.settop(L, -2);
				}
				colour = {values[0], values[1], values[2]};
				brightness = values[3];
			}
			api.settop(L, -2);
		}

		int Get(lua_State* L)
		{
			const auto& api = L_();
			auto keys = hooks_->get();
			if (!keys)
			{
				api.pushnil(L);
				return 1;
			}
			api.createtable(L, 0, 6);
			api.pushnumber(L, keys->pitch);
			api.setfield(L, -2, "pitch");
			api.pushnumber(L, keys->yaw);
			api.setfield(L, -2, "yaw");
			PushColour(L, keys->sunColor, keys->sunBrightness);
			api.setfield(L, -2, "sun");
			PushColour(L, keys->ambientColor, keys->ambientBrightness);
			api.setfield(L, -2, "ambient");
			api.pushnumber(L, keys->spreadDegrees);
			api.setfield(L, -2, "spread");
			api.pushboolean(L, hooks_->custom() ? 1 : 0);
			api.setfield(L, -2, "custom");
			return 1;
		}

		int Set(lua_State* L)
		{
			const auto& api = L_();
			if (api.type(L, 1) != Table)
				return api.typerror(L, 1, "table");
			auto keys = hooks_->get().value_or(world::SkyKeys{});
			keys.pitch = NumberField(L, 1, "pitch").value_or(keys.pitch);
			keys.yaw = NumberField(L, 1, "yaw").value_or(keys.yaw);
			keys.spreadDegrees = NumberField(L, 1, "spread").value_or(keys.spreadDegrees);
			ColourField(L, 1, "sun", keys.sunColor, keys.sunBrightness);
			ColourField(L, 1, "ambient", keys.ambientColor, keys.ambientBrightness);
			hooks_->set(keys);
			return 0;
		}

		int Reset(lua_State*)
		{
			hooks_->set(std::nullopt);
			return 0;
		}
	}

	std::expected<void, std::string> InstallSkyLibrary(const Api& api, lua_State* L, const SkyHooks& hooks)
	{
		api_ = &api;
		hooks_ = &hooks;
		int top = api.gettop(L);
		api.getfield(L, GlobalsIndex, "gmx");
		if (api.type(L, -1) != Table)
		{
			api.settop(L, top);
			api.createtable(L, 0, 1);
			api.pushvalue(L, -1);
			api.setfield(L, GlobalsIndex, "gmx");
		}
		api.createtable(L, 0, 3);
		const std::pair<const char*, CFunction> functions[] = {
			{"Get", &Get},
			{"Set", &Set},
			{"Reset", &Reset},
		};
		for (auto [name, function] : functions)
		{
			api.pushcclosure(L, function, 0);
			api.setfield(L, -2, name);
		}
		api.setfield(L, -2, "sky");
		api.settop(L, top);
		return {};
	}
}
