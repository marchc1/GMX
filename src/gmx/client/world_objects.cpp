#include "gmx/client/world_objects.h"

#include "gmx/engine/double_queries.h"
#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/lua_wrapping.h"

#include <cstring>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace gmx::client
{
	namespace
	{
		namespace wrapping = server::wrapping;
		using lua::lua_State;

		/// Registry key of the table of each object's world position, weak in its objects
		constexpr const char* PlacedKey = "gmx world objects";

		/// Pushes the table, made on first use
		void PushPlaced(const lua::Api& api, lua_State* L)
		{
			api.getfield(L, lua::RegistryIndex, PlacedKey);
			if (api.type(L, -1) == lua::Table)
				return;
			api.settop(L, -2);
			api.createtable(L, 0, 0);
			api.createtable(L, 0, 1);
			api.pushstring(L, "k");
			api.setfield(L, -2, "__mode");
			api.setmetatable(L, -2);
			api.pushvalue(L, -1);
			api.setfield(L, lua::RegistryIndex, PlacedKey);
		}

		/// ProjectedTexture:SetPos(position): remembered in world space, then placed as usual
		int SetPosWrapper(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			if (auto position = wrapping::VectorArgument(L, 2); position && api.type(L, 1) == lua::Userdata)
			{
				int top = api.gettop(L);
				PushPlaced(api, L);
				api.pushvalue(L, 1);
				api.getfield(L, lua::RegistryIndex, "Vector");
				lua::PushVector(api, L, *position, api.gettop(L));
				api.remove(L, -2);
				api.rawset(L, -3);
				api.settop(L, top);
			}
			return wrapping::CallOriginal(L);
		}

		/// How far the player goes before the projected textures are placed again. One placed from far away can stay
		/// dark once the player is near it, past the map
		constexpr double ReplaceDistance = 1024.0;

		/// A light Lua placed: its world position, and the floats GMX gave the engine for it
		struct Light
		{
			math::Vector3d world;
			math::Vector3f floats;
		};

		// DynamicLight's slots are a fixed array, so their addresses stay
		constexpr std::size_t MaxLights = 1024;
		/// How far into a dlight_t to look for the floats of its origin
		constexpr std::ptrdiff_t LightSearch = 0x40;

		std::unordered_map<std::byte*, Light>& Lights()
		{
			static std::unordered_map<std::byte*, Light> lights;
			return lights;
		}

		/// Where dlight_t keeps its origin, found the first time Lua sets one
		std::optional<std::ptrdiff_t> lightOrigin;

		math::Vector3f& LightFloats(std::byte* light)
		{
			return *reinterpret_cast<math::Vector3f*>(light + *lightOrigin);
		}

		/// dlight_t's __newindex: pos goes in from the frame, and the light is remembered
		int LightNewIndexWrapper(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = engine::ClientFrame();
			std::size_t length = 0;
			const char* key = api.type(L, 2) == lua::String ? api.tolstring(L, 2, &length) : nullptr;
			auto world = frame && key && std::string_view(key, length) == "pos" ? wrapping::VectorArgument(L, 3) : std::nullopt;
			auto* light = static_cast<std::byte*>(lua::ValueAt(api, L, 1, lua::TypeDLight));
			if (!world || !light)
				return wrapping::CallOriginal(L);
			auto floats = mirror::Narrow(*world - *frame);
			wrapping::ReplaceVector(L, 3, *world - *frame);
			int results = wrapping::CallOriginal(L);
			// zeros could be any field
			bool zero = floats.x == 0.0f && floats.y == 0.0f && floats.z == 0.0f;
			for (std::ptrdiff_t at = 0; !lightOrigin && !zero && at + 12 <= LightSearch; at += 4)
			{
				math::Vector3f found;
				std::memcpy(&found, light + at, sizeof(found));
				if (mirror::SameBits(found, floats))
					lightOrigin = at;
			}
			if (!lightOrigin)
				return results;
			auto& lights = Lights();
			if (lights.size() >= MaxLights && !lights.contains(light))
				lights.clear();
			lights[light] = {*world, floats};
			return results;
		}

		/// object:method(...) with what's on top as its arguments, errors caught
		bool CallMethodWith(const lua::Api& api, lua_State* L, int object, const char* method, int arguments)
		{
			api.getfield(L, object, method);
			if (api.type(L, -1) != lua::Function)
			{
				api.settop(L, -(arguments + 2));
				return false;
			}
			api.insert(L, -(arguments + 1));
			api.pushvalue(L, object);
			api.insert(L, -(arguments + 1));
			if (api.pcall(L, arguments + 1, 0, 0) != 0)
			{
				api.settop(L, -2);
				return false;
			}
			return true;
		}
	}

	std::expected<void, std::string> InstallWorldObjects(const lua::Api& api, lua_State* L)
	{
		if (auto wrapped = wrapping::Wrap(api, L, "ProjectedTexture", "SetPos", &SetPosWrapper); !wrapped)
			return wrapped;
		return wrapping::Wrap(api, L, "dlight_t", "__newindex", &LightNewIndexWrapper);
	}

	// the lights still holding what GMX gave them. A slot something else took is forgotten
	void ShiftLights(const math::Vector3d& frame)
	{
		auto& lights = Lights();
		for (auto at = lights.begin(); at != lights.end();)
		{
			auto& floats = LightFloats(at->first);
			if (!mirror::SameBits(floats, at->second.floats))
			{
				at = lights.erase(at);
				continue;
			}
			at->second.floats = mirror::Narrow(at->second.world - frame);
			floats = at->second.floats;
			++at;
		}
	}

	void PlaceProjectedTextures(lua_State* L, const math::Vector3d& frame, const math::Vector3d& player)
	{
		static std::optional<math::Vector3d> placedFrame;
		static math::Vector3d placedFrom;
		bool moved = placedFrame && (placedFrame->x != 0.0 || placedFrame->y != 0.0 || placedFrame->z != 0.0) &&
			math::Length(player - placedFrom) > ReplaceDistance;
		if (placedFrame == frame && !moved)
			return;
		placedFrame = frame;
		placedFrom = player;
		const auto* api = lua::LoadedApi();
		if (!api || !L)
			return;
		int top = api->gettop(L);
		PushPlaced(*api, L);
		int placed = api->gettop(L);
		api->pushnil(L);
		while (api->next(L, placed))
		{
			int object = api->gettop(L) - 1;
			int value = api->gettop(L);
			if (api->type(L, object) == lua::Userdata)
			{
				api->pushvalue(L, value);
				if (CallMethodWith(*api, L, object, "SetPos", 1))
					CallMethodWith(*api, L, object, "Update", 0);
			}
			api->settop(L, object);
		}
		api->settop(L, top);
	}
}
