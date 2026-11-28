#include "gmx/lua/userdata_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/lua/lua_api.h"
#include "gmx/lua/userdata.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"

#include <cstring>
#include <format>
#include <optional>

namespace gmx::lua
{
	namespace
	{
		// ILuaBase slots, which the symbolled Linux lua_shared_srv.so agrees with (no virtual destructor)
		constexpr int NewUserdataSlot = 17;
		constexpr int PushVectorSlot = 49;

		// mov rcx, [rcx + state]; mov edx, edx; jmp lua_newuserdata
		constexpr const char* NewUserdataPattern = "48 8B 49 ?? 8B D2 E9";
		constexpr std::size_t StateOffsetByte = 3;

		// NewUserdata(size) through the vtable, then the Vector written in
		constexpr const char* PushVectorPattern = "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 48 8B DA BA ?? ?? ?? ?? 48 8B F9 FF 90";
		constexpr std::size_t PushVectorSize = 17;
		constexpr std::size_t PushVectorSlotOffset = 26;

		using NewUserdataFn = void* (*)(void* self, unsigned int size);

		struct State
		{
			std::optional<Detour> detour;
			NewUserdataFn original = nullptr;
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

		std::span<const std::byte> BytesAt(const ModuleImage& image, std::uintptr_t address)
		{
			auto begin = reinterpret_cast<std::uintptr_t>(image.image.data());
			if (address < begin || address >= begin + image.image.size())
				return {};
			return image.image.subspan(address - begin);
		}

		bool Matches(const ModuleImage& image, std::uintptr_t address, const char* pattern)
		{
			auto signature = Signature::Parse(pattern);
			return signature && signature->MatchesStartOf(BytesAt(image, address));
		}
	}

	std::expected<UserdataSites, std::string> UserdataSites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CLuaInterface");
		if (!vtable)
			return std::unexpected(vtable.error());

		auto newUserdata = (*vtable)[NewUserdataSlot];
		if (!Matches(image, newUserdata, NewUserdataPattern))
			return std::unexpected("CLuaInterface::NewUserdata doesn't look as expected");

		auto pushVector = (*vtable)[PushVectorSlot];
		if (!Matches(image, pushVector, PushVectorPattern))
			return std::unexpected("CLuaInterface::PushVector doesn't look as expected");
		auto size = ReadAt<std::uint32_t>(pushVector + PushVectorSize);
		auto slot = ReadAt<std::int32_t>(pushVector + PushVectorSlotOffset);
		if (size != StockVectorSize)
			return std::unexpected(std::format("a Vector userdata is {:#x} bytes, expected {:#x}", size, StockVectorSize));
		if (slot != NewUserdataSlot * static_cast<std::int32_t>(sizeof(void*)))
			return std::unexpected(std::format("PushVector calls slot {:#x}, not NewUserdata", slot));

		return UserdataSites{.newUserdata = newUserdata, .stateOffset = ReadAt<std::uint8_t>(newUserdata + StateOffsetByte)};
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

		auto sites = UserdataSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->newUserdata), reinterpret_cast<void*>(&NewUserdataHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Current();
		state.original = detour->Original<NewUserdataFn>();
		state.stateOffset = sites->stateOffset;
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));

		SetLoadedApi(*api);
		return {};
	}
}
