#include "gmx/server/lua_stored_vectors.h"

#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/server/lua_wrapping.h"
#include "gmx/vphysics/contact_point_patch.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using namespace wrapping;

		/// What argument 1 is
		enum class Owner
		{
			Entity,
			DamageInfo,
			EffectData,
			MoveData,
		};

		enum class Key
		{
			None,
			/// argument 2 names the slot, a string or a number
			Argument,
		};

		struct Store
		{
			const char* meta;
			const char* setter;
			const char* getter;
			Owner owner;
			Key key;
			/// a second name for the same pair, or null
			const char* aliasSetter = nullptr;
			const char* aliasGetter = nullptr;
		};

		const Store Stores[] = {
			{"Entity", "SetNW2Vector", "GetNW2Vector", Owner::Entity, Key::Argument, "SetNetworked2Vector", "GetNetworked2Vector"},
			{"Entity", "SetDTVector", "GetDTVector", Owner::Entity, Key::Argument},
			{"CTakeDamageInfo", "SetDamagePosition", "GetDamagePosition", Owner::DamageInfo, Key::None},
			{"CTakeDamageInfo", "SetReportedPosition", "GetReportedPosition", Owner::DamageInfo, Key::None},
			{"CEffectData", "SetOrigin", "GetOrigin", Owner::EffectData, Key::None},
			{"CEffectData", "SetStart", "GetStart", Owner::EffectData, Key::None},
			{"CMoveData", "SetConstraintCenter", "GetConstraintCenter", Owner::MoveData, Key::None},
		};

		// past this many, forget them all
		constexpr std::size_t MaxKept = 1 << 16;

		struct Kept
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		using Slot = std::tuple<const Store*, const void*, std::string>;

		std::map<Slot, Kept>& KeptValues()
		{
			static std::map<Slot, Kept> kept;
			return kept;
		}

		const void* OwnerOf(lua_State* L, const Store& store)
		{
			switch (store.owner)
			{
			case Owner::DamageInfo:
				return lua::ValueAt(Lua(), L, 1, lua::TypeDamageInfo);
			case Owner::EffectData:
				return lua::ValueAt(Lua(), L, 1, lua::TypeEffectData);
			case Owner::MoveData:
				return lua::ValueAt(Lua(), L, 1, lua::TypeMoveData);
			case Owner::Entity:
				break;
			}
			auto handle = lua::EntityHandleAt(Lua(), L, 1);
			auto entities = TrackedEntities();
			return (entities && handle) ? entities->FromHandle(*handle) : nullptr;
		}

		std::optional<Slot> SlotOf(lua_State* L, const Store& store)
		{
			auto* owner = OwnerOf(L, store);
			if (!owner)
				return std::nullopt;
			std::string key;
			if (store.key == Key::Argument)
			{
				const auto& api = Lua();
				if (api.type(L, 2) != lua::String && api.type(L, 2) != lua::Number)
					return std::nullopt;
				std::size_t length = 0;
				// a number's string, the way Lua prints it, without converting the stack slot
				if (api.type(L, 2) == lua::Number)
					key = std::to_string(api.tonumber(L, 2));
				else
					key.assign(api.tolstring(L, 2, &length), length);
			}
			return Slot{&store, owner, std::move(key)};
		}

		int Setter(lua_State* L)
		{
			const auto& store = *static_cast<const Store*>(Lua().touserdata(L, Data));
			auto slot = SlotOf(L, store);
			auto value = VectorArgument(L, store.key == Key::Argument ? 3 : 2);
			int results = CallOriginal(L);
			if (!slot || !value)
				return results;
			auto& kept = KeptValues();
			auto floats = mirror::Narrow(*value);
			if (math::Vector3d(floats) == *value)
			{
				kept.erase(*slot);
				return results;
			}
			if (kept.size() >= MaxKept)
				kept.clear();
			kept[*slot] = {floats, *value};
			// what an effect is played with goes out as its floats
			if (std::string_view(store.meta) == "CEffectData")
				engine::NoteSentDouble(*value);
			return results;
		}

		int Getter(lua_State* L)
		{
			const auto& store = *static_cast<const Store*>(Lua().touserdata(L, Data));
			auto slot = SlotOf(L, store);
			int results = CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (!slot || !vector)
				return results;
			auto& kept = KeptValues();
			auto found = kept.find(*slot);
			if (found != kept.end() && mirror::SameBits(found->second.floats, vector->Floats()))
				vector->Set(found->second.value);
			return results;
		}
	}

	namespace
	{
		// CTakeDamageInfo: force, then these
		constexpr std::ptrdiff_t DamagePositionField = 0x0C;
		constexpr std::ptrdiff_t ReportedPositionField = 0x18;

		const Store& DamageStore(bool reported)
		{
			return Stores[reported ? 3 : 2];
		}

		math::Vector3f DamageFloats(const void* info, bool reported)
		{
			math::Vector3f floats;
			std::memcpy(&floats, static_cast<const std::byte*>(info) + (reported ? ReportedPositionField : DamagePositionField), sizeof(floats));
			return floats;
		}
	}

	void KeepDamagePosition(const void* info, bool reported, const math::Vector3d& position)
	{
		auto& kept = KeptValues();
		if (kept.size() >= MaxKept)
			kept.clear();
		kept[Slot{&DamageStore(reported), info, std::string{}}] = {mirror::Narrow(position), position};
	}

	void ContactPointsToDouble(lua_State* L, int arguments)
	{
		if (!vphysics::HasRecentContactPoints())
			return;
		vphysics::AgeRecentContactPoints();
		const auto& api = Lua();
		int top = api.gettop(L);
		for (int i = std::max(top - arguments + 1, 1); i <= top; ++i)
		{
			if (api.type(L, i) != lua::Table)
				continue;
			api.getfield(L, i, "HitPos");
			if (auto vector = lua::VectorRef::At(api, L, -1))
			{
				if (auto value = vphysics::RecentContactPoint(vector->Floats()))
					vector->Set(*value);
			}
			api.settop(L, top);
		}
	}

	std::optional<math::Vector3d> DamagePosition(const void* info, bool reported)
	{
		auto& kept = KeptValues();
		auto found = kept.find(Slot{&DamageStore(reported), info, std::string{}});
		if (found == kept.end() || !mirror::SameBits(found->second.floats, DamageFloats(info, reported)))
			return std::nullopt;
		return found->second.value;
	}

	std::expected<void, std::string> InstallStoredVectors(const lua::Api& api, lua_State* L)
	{
		std::string missing;
		auto wrap = [&](const char* meta, const char* field, lua::CFunction function, const Store& store) {
			if (!field)
				return;
			if (auto wrapped = WrapWith(api, L, meta, field, function, &store); !wrapped)
				missing += (missing.empty() ? "" : ", ") + wrapped.error();
		};
		for (const auto& store : Stores)
		{
			wrap(store.meta, store.setter, &Setter, store);
			wrap(store.meta, store.getter, &Getter, store);
			wrap(store.meta, store.aliasSetter, &Setter, store);
			wrap(store.meta, store.aliasGetter, &Getter, store);
		}
		if (!missing.empty())
			return std::unexpected(missing);
		return {};
	}
}
