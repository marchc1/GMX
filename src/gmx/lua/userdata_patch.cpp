#include "gmx/lua/userdata_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/lua/lua_api.h"
#include "gmx/lua/userdata.h"
#include "gmx/lua/userdata_sites.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"

#include <cstddef>
#include <cstring>
#include <format>
#include <span>
#include <optional>

namespace gmx::lua
{
	namespace
	{
		using NewUserdataFn = void* (*)(void* self, unsigned int size);

		struct State
		{
			std::optional<Detour> detour;
			NewUserdataFn original = nullptr;
			/// CLuaInterface::NewUserdata itself: detoured while the detour is on
			NewUserdataFn target = nullptr;
			std::ptrdiff_t stateOffset = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void* NewUserdataHook(void* self, unsigned int size)
		{
			auto& state = Current();
			if (size == StockVectorSize)
			{
				auto userdata = state.original(self, static_cast<unsigned int>(GmxVectorSize));
				if (userdata)
					MarkDoublesUnset(userdata);
				return userdata;
			}
			// any other userdata this size gets room it doesn't use
			if (size == StockMatrixSize)
			{
				auto userdata = state.original(self, static_cast<unsigned int>(GmxMatrixSize));
				if (userdata)
					MarkMatrixDoublesUnset(userdata);
				return userdata;
			}
			return state.original(self, size);
		}

		/// In the vtable's NewUserdata slot where PushVector and PushAngle would otherwise skip it (UserdataSites::
		/// redirectSlot): another address there sends them through the vtable, here, and on to the detoured function
		void* NewUserdataVirtual(void* self, unsigned int size)
		{
			return Current().target(self, size);
		}
	}

	std::expected<UserdataSites, std::string> UserdataSites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CLuaInterface");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto newUserdataSlot = sites::NewUserdataSlot.Get();
		if (!newUserdataSlot)
			return std::unexpected(newUserdataSlot.error());

		auto newUserdata = sites::NewUserdata.ResolveAt((*vtable)[*newUserdataSlot]);
		if (!newUserdata)
			return std::unexpected(newUserdata.error());
		auto stateOffset = newUserdata->Capture<std::ptrdiff_t>("state");
		if (!stateOffset)
			return std::unexpected(stateOffset.error());

		auto pushVector = sites::PushVector.Resolve(image);
		if (!pushVector)
			return std::unexpected(pushVector.error());
		auto size = pushVector->Capture<std::uint32_t>("size");
		auto slot = pushVector->Capture<std::int32_t>("slot");
		if (!size || !slot)
			return std::unexpected(!size ? size.error() : slot.error());
		if (*size != StockVectorSize)
			return std::unexpected(std::format("a Vector userdata is {:#x} bytes, expected {:#x}", *size, StockVectorSize));
		if (*slot != *newUserdataSlot * static_cast<std::int32_t>(sizeof(void*)))
			return std::unexpected(std::format("PushVector calls slot {:#x}, not NewUserdata", *slot));

		UserdataSites sites{.newUserdata = newUserdata->Address(), .stateOffset = *stateOffset};
		// GCC's PushVector calls lua_newuserdata itself while the slot still holds NewUserdata
		if (auto inlined = pushVector->Capture<std::uintptr_t>("inlined"))
		{
			if (*inlined != sites.newUserdata)
				return std::unexpected(std::format("PushVector compares its slot with {:#x}, not NewUserdata", *inlined));
			sites.redirectSlot = &(*vtable)[*newUserdataSlot];
		}
		return sites;
	}

	lua_State* StateOf(void* luaInterface)
	{
		auto& state = Current();
		if (!luaInterface || !state.stateOffset)
			return nullptr;
		lua_State* L;
		std::memcpy(&L, static_cast<std::byte*>(luaInterface) + state.stateOffset, sizeof(L));
		return L;
	}

	std::expected<void, std::string> UserdataPatch::Apply(const ModuleImage& image)
	{
		auto api = Api::Load(image);
		if (!api)
			return std::unexpected(api.error());

		auto found = UserdataSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(found->newUserdata), reinterpret_cast<void*>(&NewUserdataHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Current();
		state.original = detour->Original<NewUserdataFn>();
		state.target = reinterpret_cast<NewUserdataFn>(found->newUserdata);
		state.stateOffset = found->stateOffset;
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));

		if (found->redirectSlot)
		{
			auto thunk = reinterpret_cast<std::uintptr_t>(&NewUserdataVirtual);
			if (!platform::WriteCode(const_cast<std::uintptr_t*>(found->redirectSlot), std::as_bytes(std::span(&thunk, 1))))
				return std::unexpected("CLuaInterface's vtable can't be made writable");
		}

		SetLoadedApi(*api);
		return {};
	}
}
