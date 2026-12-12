#include "gmx/client/effect_data.h"

#include "gmx/engine/double_queries.h"
#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/lua_wrapping.h"

#include <array>
#include <cstring>
#include <map>
#include <optional>
#include <utility>

namespace gmx::client
{
	namespace
	{
		namespace wrapping = server::wrapping;
		using lua::lua_State;

		// past this many, forget them all
		constexpr std::size_t MaxKept = 1 << 16;

		enum class Field
		{
			Origin,
			Start,
		};
		constexpr Field Origin = Field::Origin;
		constexpr Field Start = Field::Start;

		struct Kept
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		struct State
		{
			ClientBinary binary;
			std::map<std::pair<const void*, Field>, Kept> kept;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		math::Vector3f* FloatsOf(void* data, Field field)
		{
			const auto& b = Current().binary;
			return reinterpret_cast<math::Vector3f*>(static_cast<std::byte*>(data) + (field == Field::Origin ? b.effectOrigin : b.effectStart));
		}

		/// The frame, when it's away from the origin
		std::optional<math::Vector3d> Moved()
		{
			auto frame = engine::ClientFrame();
			if (!frame || (frame->x == 0.0 && frame->y == 0.0 && frame->z == 0.0))
				return std::nullopt;
			return frame;
		}

		/// What Lua sets goes in as its world float, and its double is kept
		int Setter(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto field = *static_cast<const Field*>(api.touserdata(L, wrapping::Data));
			auto* data = lua::ValueAt(api, L, 1, lua::TypeEffectData);
			auto value = wrapping::VectorArgument(L, 2);
			int results = wrapping::CallOriginal(L);
			if (!data || !value)
				return results;
			auto& kept = Current().kept;
			if (kept.size() >= MaxKept)
				kept.clear();
			kept[{data, field}] = {mirror::Narrow(*value), *value};
			return results;
		}

		/// The kept double while the data still has its float, else what the engine put there, from the frame
		int Getter(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto field = *static_cast<const Field*>(api.touserdata(L, wrapping::Data));
			auto* data = lua::ValueAt(api, L, 1, lua::TypeEffectData);
			int results = wrapping::CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(api, L, 1) : std::nullopt;
			if (!data || !vector)
				return results;
			const auto& kept = Current().kept;
			auto found = kept.find({data, field});
			if (found != kept.end() && mirror::SameBits(found->second.floats, vector->Floats()))
				vector->Set(found->second.value);
			else if (auto frame = Moved())
				vector->Set(vector->Get() + *frame);
			return results;
		}

		/// EffectData(): Lua's, so what it holds is world positions from the start
		int NewWrapper(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			int results = wrapping::CallOriginal(L);
			auto* data = results >= 1 ? lua::ValueAt(api, L, 1, lua::TypeEffectData) : nullptr;
			if (!data)
				return results;
			auto& kept = Current().kept;
			if (kept.size() >= MaxKept)
				kept.clear();
			for (auto field : {Field::Origin, Field::Start})
			{
				auto floats = *FloatsOf(data, field);
				kept[{data, field}] = {floats, math::Vector3d(floats)};
			}
			return results;
		}

		/// util.Effect(name, data, ...): the data's world positions from the frame while the effect starts
		int EffectWrapper(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = Moved();
			auto* data = frame ? lua::ValueAt(api, L, 2, lua::TypeEffectData) : nullptr;
			if (!data || api.type(L, 2) != lua::Userdata)
				return wrapping::CallOriginal(L);
			std::array<std::optional<math::Vector3f>, 2> restore;
			const auto& kept = Current().kept;
			for (auto field : {Field::Origin, Field::Start})
			{
				auto* floats = FloatsOf(data, field);
				auto found = kept.find({data, field});
				if (found == kept.end() || !mirror::SameBits(found->second.floats, *floats))
					continue;
				restore[static_cast<std::size_t>(field)] = *floats;
				*floats = mirror::Narrow(found->second.value - *frame);
			}
			int results = wrapping::CallOriginal(L);
			for (auto field : {Field::Origin, Field::Start})
			{
				if (auto floats = restore[static_cast<std::size_t>(field)])
					*FloatsOf(data, field) = *floats;
			}
			return results;
		}
	}

	std::expected<void, std::string> InstallEffectData(const lua::Api& api, lua_State* L, const ClientBinary& binary)
	{
		Current().binary = binary;
		std::string missing;
		auto note = [&](std::expected<void, std::string> wrapped) {
			if (!wrapped)
				missing += (missing.empty() ? "" : ", ") + wrapped.error();
		};
		note(wrapping::WrapWith(api, L, "CEffectData", "SetOrigin", &Setter, &Origin));
		note(wrapping::WrapWith(api, L, "CEffectData", "GetOrigin", &Getter, &Origin));
		note(wrapping::WrapWith(api, L, "CEffectData", "SetStart", &Setter, &Start));
		note(wrapping::WrapWith(api, L, "CEffectData", "GetStart", &Getter, &Start));
		note(wrapping::WrapLibrary(api, L, "util", "Effect", &EffectWrapper));
		note(wrapping::WrapGlobal(api, L, "EffectData", &NewWrapper));
		if (!missing.empty())
			return std::unexpected(missing);
		return {};
	}
}
