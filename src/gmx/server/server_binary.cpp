#include "gmx/server/server_binary.h"

#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/datadesc.h"

#include <format>
#include <span>

namespace gmx::server
{
	namespace
	{
		// Slots match the symbolled Linux server_srv.so of the same build; neither class has a virtual destructor
		constexpr int OnAddEntitySlot = 0;
		constexpr int OnRemoveEntitySlot = 1;
		constexpr int GameFrameSlot = 6;

		// m_iNumEnts++, `and eax, ENT_ENTRY_MASK` on the handle, then pEnt->GetBaseEntity()
		constexpr const char* OnAddEntityPattern =
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B 00 48 8B F9 FF 81 ?? ?? ?? ?? 25 FF 3F 00 00 "
			"3B 81 ?? ?? ?? ?? 7E 06 89 81 ?? ?? ?? ?? 48 8B 02 48 8B CA FF 50";

		constexpr const char* OnRemoveEntityPattern = "40 53 48 83 EC 20 48 8B 02 48 8B D9 48 8B CA FF 50";

		// keeps `simulating` in ebx
		constexpr const char* GameFramePattern = "40 53 48 83 EC 40 80 3D ?? ?? ?? ?? 00 0F B6 DA";

		std::span<const std::byte> BytesAt(const ModuleImage& image, std::uintptr_t address)
		{
			auto begin = reinterpret_cast<std::uintptr_t>(image.image.data());
			if (address < begin || address >= begin + image.image.size())
				return {};
			return image.image.subspan(address - begin);
		}

		/// The vtable entry, checked against the code it should hold. Returns where the pattern ends
		std::expected<std::uintptr_t, std::string> VirtualAt(const ModuleImage& image, const std::uintptr_t* vtable,
			int slot, const char* pattern, const char* what)
		{
			auto function = vtable[slot];
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			if (!signature->MatchesStartOf(BytesAt(image, function)))
				return std::unexpected(std::format("{} at {:#x} doesn't look as expected", what, function));
			return function;
		}
	}

	std::expected<ServerBinary, std::string> ServerBinary::Find(const ModuleImage& image)
	{
		auto entityList = platform::FindVTable(image, "CGlobalEntityList");
		if (!entityList)
			return std::unexpected(entityList.error());
		auto gameDll = platform::FindVTable(image, "CServerGameDLL");
		if (!gameDll)
			return std::unexpected(gameDll.error());

		ServerBinary binary;

		auto onAdd = VirtualAt(image, *entityList, OnAddEntitySlot, OnAddEntityPattern, "CGlobalEntityList::OnAddEntity");
		if (!onAdd)
			return std::unexpected(onAdd.error());
		auto onRemove = VirtualAt(image, *entityList, OnRemoveEntitySlot, OnRemoveEntityPattern, "CGlobalEntityList::OnRemoveEntity");
		if (!onRemove)
			return std::unexpected(onRemove.error());
		auto gameFrame = VirtualAt(image, *gameDll, GameFrameSlot, GameFramePattern, "CServerGameDLL::GameFrame");
		if (!gameFrame)
			return std::unexpected(gameFrame.error());

		binary.onAddEntity = *onAdd;
		binary.onRemoveEntity = *onRemove;
		binary.gameFrame = *gameFrame;

		// the byte after each pattern's `call [rax + slot]`
		auto addSlot = ReadAt<std::uint8_t>(*onAdd + Signature::Parse(OnAddEntityPattern)->Size());
		auto removeSlot = ReadAt<std::uint8_t>(*onRemove + Signature::Parse(OnRemoveEntityPattern)->Size());
		if (addSlot != removeSlot)
			return std::unexpected(std::format("GetBaseEntity is slot {:#x} in OnAddEntity but {:#x} in OnRemoveEntity", addSlot, removeSlot));
		binary.getBaseEntitySlot = addSlot;

		auto absOrigin = FindDataDescOffset(image, "m_vecAbsOrigin", FieldType::PositionVector);
		if (!absOrigin)
			return std::unexpected(std::format("CBaseEntity::m_vecAbsOrigin: {}", absOrigin.error()));
		binary.absOriginOffset = *absOrigin;

		return binary;
	}
}
