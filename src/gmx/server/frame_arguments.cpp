#include "gmx/server/frame_arguments.h"

#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/lua_stored_vectors.h"
#include "gmx/server/lua_wrapping.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using wrapping::Lua;

		constexpr const char* Slots = "gmx.frame_arguments";
		constexpr std::array<const char*, 4> PointFields = {"HitPos", "StartPos", "Src", "Pos"};
		// a trace inside a bullet table (PostEntityFireBullets)
		constexpr const char* Nested = "Trace";
		constexpr std::uint8_t TypeDamageInfo = 15;
		// CTakeDamageInfo: force, then the damage and reported positions
		constexpr std::array<std::ptrdiff_t, 2> DamagePositions = {0x0C, 0x18};

		/// Relative to the frame: small next to its origin. A world position isn't
		bool Relative(const math::Vector3f& v, const EntityFrame& frame)
		{
			auto largest = std::max({std::abs(frame.Origin().x), std::abs(frame.Origin().y), std::abs(frame.Origin().z)});
			return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}) <= largest * 0.5;
		}

		void PushSlots(lua_State* L)
		{
			const auto& api = Lua();
			api.getfield(L, lua::RegistryIndex, Slots);
			if (api.type(L, -1) == lua::Table)
				return;
			api.settop(L, -2);
			api.createtable(L, 0, 0);
			api.pushvalue(L, -1);
			api.setfield(L, lua::RegistryIndex, Slots);
		}

		/// The fields of the table at index, to world space. Whether it's a bullet the game reads back afterwards
		bool TableToWorld(lua_State* L, int index, const EntityFrame& frame)
		{
			const auto& api = Lua();
			bool bullet = false;
			for (const char* field : PointFields)
			{
				api.getfield(L, index, field);
				if (auto vector = lua::VectorRef::At(api, L, -1); vector && Relative(vector->Floats(), frame))
				{
					vector->Set(frame.Absolute(vector->Floats()));
					bullet = bullet || std::strcmp(field, "Src") == 0;
				}
				api.settop(L, -2);
			}
			api.getfield(L, index, Nested);
			if (api.type(L, -1) == lua::Table)
				TableToWorld(L, api.gettop(L), frame);
			api.settop(L, -2);
			return bullet;
		}

		void TableToFrame(lua_State* L, int index, const EntityFrame& frame)
		{
			const auto& api = Lua();
			for (const char* field : PointFields)
			{
				api.getfield(L, index, field);
				if (auto vector = lua::VectorRef::At(api, L, -1); vector && !Relative(vector->Floats(), frame))
					vector->Set(vector->Get() - frame.Origin());
				api.settop(L, -2);
			}
			api.getfield(L, index, Nested);
			if (api.type(L, -1) == lua::Table)
				TableToFrame(L, api.gettop(L), frame);
			api.settop(L, -2);
		}

		math::Vector3f& DamageField(void* info, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<math::Vector3f*>(static_cast<std::byte*>(info) + offset);
		}

		bool DamageToWorld(void* info, const EntityFrame& frame)
		{
			bool any = false;
			for (std::size_t i = 0; i < DamagePositions.size(); ++i)
			{
				auto& floats = DamageField(info, DamagePositions[i]);
				bool zero = floats.x == 0.0f && floats.y == 0.0f && floats.z == 0.0f;
				if (!Relative(floats, frame) || (zero && !frame.DamageAtOrigin(i == 1)))
					continue;
				auto world = frame.Absolute(floats);
				floats = mirror::Narrow(world);
				KeepDamagePosition(info, i == 1, world);
				any = true;
			}
			return any;
		}

		void DamageToFrame(void* info, const EntityFrame& frame)
		{
			for (std::size_t i = 0; i < DamagePositions.size(); ++i)
			{
				auto& floats = DamageField(info, DamagePositions[i]);
				if (Relative(floats, frame))
					continue;
				auto world = DamagePosition(info, i == 1).value_or(math::Vector3d(floats));
				floats = mirror::Narrow(world - frame.Origin());
			}
		}
	}

	ConvertedArguments ArgumentsToWorld(lua_State* L, int arguments, const EntityFrame& frame)
	{
		const auto& api = Lua();
		ConvertedArguments converted;
		int top = api.gettop(L);
		int first = top - arguments + 1;
		for (int i = std::max(first, 1); i <= top; ++i)
		{
			if (api.type(L, i) == lua::Table)
			{
				if (!TableToWorld(L, i, frame))
					continue;
				PushSlots(L);
				int slot = static_cast<int>(api.objlen(L, -1)) + 1;
				api.pushvalue(L, i);
				api.rawseti(L, -2, slot);
				api.settop(L, -2);
				converted.tables.push_back(slot);
			}
			else if (api.type(L, i) == lua::Userdata)
			{
				auto* userdata = api.touserdata(L, i);
				if (!userdata || lua::TypeOf(userdata) != TypeDamageInfo)
					continue;
				auto* info = lua::ValueAt(api, L, i);
				if (info && DamageToWorld(info, frame))
					converted.damage.push_back(info);
			}
		}
		api.settop(L, top);
		return converted;
	}

	void ArgumentsToFrame(lua_State* L, const ConvertedArguments& converted, const EntityFrame& frame)
	{
		const auto& api = Lua();
		int top = api.gettop(L);
		if (!converted.tables.empty())
		{
			PushSlots(L);
			int slots = api.gettop(L);
			// last first, so the slots empty from the end
			for (auto slot = converted.tables.rbegin(); slot != converted.tables.rend(); ++slot)
			{
				api.pushnumber(L, *slot);
				api.rawget(L, slots);
				if (api.type(L, -1) == lua::Table)
					TableToFrame(L, api.gettop(L), frame);
				api.settop(L, slots);
				api.pushnil(L);
				api.rawseti(L, slots, *slot);
			}
		}
		for (auto* info : converted.damage)
			DamageToFrame(info, frame);
		api.settop(L, top);
	}
}
