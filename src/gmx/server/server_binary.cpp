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

		// the class list loop with CLuaClass::InitClasses inlined, up to `mov rcx, [g_Lua]`
		constexpr const char* InitLuaClassesPattern =
			"48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 89 5C 24 30 48 89 6C 24 38 33 ED "
			"48 89 74 24 40 48 89 7C 24 48 4C 89 74 24 20 44 8B F5 39 68 10 0F 8E ?? ?? ?? ?? 0F 1F 44 00 00 "
			"48 8B 00 41 8B CE 48 8B 3C C8 48 8B 0D";
		constexpr const char* InitLuaClassesError = "Error initializing class %s\n";

		constexpr const char* VPhysicsUpdatePattern =
			"48 8B C4 55 48 8B EC 48 81 EC 80 00 00 00 48 89 58 10 48 8B DA 48 89 78 F0 48 8B F9";
		constexpr const char* VPhysicsUpdateWarning = "Ignoring unreasonable position (%f,%f,%f) from vphysics! (entity %s)\n";
		/// How far into the function each warning is used
		constexpr std::size_t FunctionReach = 0x400;

		// CBaseEntity::CalcAbsolutePosition (0x1802dacd0 in 2026.09.17): returns unless m_iEFlags has
		// EFL_DIRTY_ABSTRANSFORM (bit 11)
		constexpr const char* CalcAbsolutePositionPattern =
			"4C 8B DC 53 48 81 EC 90 00 00 00 48 8B D9 8B 89 ?? ?? ?? ?? 8B C1 C1 E8 0B A8 01 0F 84";
		constexpr std::size_t CalcAbsoluteFlagsDisplacement = 16;
		// in it: AngleMatrix(m_angRotation, m_vecOrigin, m_rgflCoordinateFrame)
		constexpr const char* LocalMatrixPattern = "48 8D B3 ?? ?? ?? ?? 4D 89 73 F0 48 8B CE 4D 89 7B E8 E8";
		constexpr std::size_t LocalRotationDisplacement = 3;
		constexpr std::size_t AngleMatrixCall = 18;
		// then ConcatTransforms(GetParentToWorldTransform(scratch), m_rgflCoordinateFrame, tmp)
		constexpr const char* ParentMatrixPattern =
			"48 8D 54 24 50 48 8B CB E8 ?? ?? ?? ?? 48 8B C8 4C 8D 44 24 20 48 8D 93 ?? ?? ?? ?? E8";
		constexpr std::size_t ParentToWorldCall = 8;
		constexpr std::size_t ConcatTransformsCall = 28;
		/// How far into CalcAbsolutePosition those are
		constexpr std::size_t CalcAbsoluteReach = 0x100;

		std::expected<std::uintptr_t, std::string> FindUniqueIn(std::span<const std::byte> code, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto offset = signature->FindUnique(code);
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));
			return reinterpret_cast<std::uintptr_t>(code.data()) + *offset;
		}

		/// Whether code within reach of function loads the address of this string (lea reg, [rip + text])
		bool ReferencesString(const ModuleImage& image, std::uintptr_t function, std::string_view text)
		{
			std::string_view haystack(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			auto found = haystack.find(std::string(text) + '\0');
			if (found == std::string_view::npos)
				return false;
			auto target = image.base + found;

			for (auto at = function; at + 7 <= function + FunctionReach; ++at)
			{
				auto rex = ReadAt<std::uint8_t>(at);
				if ((rex & 0xFB) == 0x48 && ReadAt<std::uint8_t>(at + 1) == 0x8D && (ReadAt<std::uint8_t>(at + 2) & 0xC7) == 0x05 &&
					RelativeTarget(at + 3) == target)
					return true;
			}
			return false;
		}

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

	namespace
	{
		std::expected<ServerBinary, std::string> Search(const ModuleImage& image);
	}

	std::expected<ServerBinary, std::string> ServerBinary::Find(const ModuleImage& image)
	{
		static std::uintptr_t cachedBase = 0;
		static std::expected<ServerBinary, std::string> cached = std::unexpected("not searched");
		if (cachedBase != image.base)
		{
			cached = Search(image);
			cachedBase = image.base;
		}
		return cached;
	}

	namespace
	{
		std::expected<ServerBinary, std::string> Search(const ModuleImage& image)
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

			auto physicsObject = FindDataDescOffset(image, "m_pPhysicsObject", FieldType::Custom);
			if (!physicsObject)
				return std::unexpected(std::format("CBaseEntity::m_pPhysicsObject: {}", physicsObject.error()));
			binary.physicsObjectOffset = *physicsObject;

			auto moveType = FindDataDescOffset(image, "m_MoveType", FieldType::Unchecked);
			if (!moveType)
				return std::unexpected(std::format("CBaseEntity::m_MoveType: {}", moveType.error()));
			binary.moveTypeOffset = *moveType;

			auto engineFlags = FindDataDescOffset(image, "m_iEFlags", FieldType::Integer);
			if (!engineFlags)
				return std::unexpected(std::format("CBaseEntity::m_iEFlags: {}", engineFlags.error()));
			binary.engineFlagsOffset = *engineFlags;

			auto coordinateFrame = FindDataDescOffset(image, "m_rgflCoordinateFrame", FieldType::Unchecked);
			if (!coordinateFrame)
				return std::unexpected(std::format("CBaseEntity::m_rgflCoordinateFrame: {}", coordinateFrame.error()));
			binary.coordinateFrameOffset = *coordinateFrame;

			auto localOrigin = FindDataDescOffset(image, "m_vecOrigin", FieldType::Vector);
			if (!localOrigin)
				return std::unexpected(std::format("CBaseEntity::m_vecOrigin: {}", localOrigin.error()));
			binary.localOriginOffset = *localOrigin;

			auto moveParent = FindDataDescOffset(image, "m_hMoveParent", FieldType::Unchecked);
			if (!moveParent)
				return std::unexpected(std::format("CBaseEntity::m_hMoveParent: {}", moveParent.error()));
			binary.moveParentOffset = *moveParent;

			auto parentAttachment = FindDataDescOffset(image, "m_iParentAttachment", FieldType::Unchecked);
			if (!parentAttachment)
				return std::unexpected(std::format("CBaseEntity::m_iParentAttachment: {}", parentAttachment.error()));
			binary.parentAttachmentOffset = *parentAttachment;

			auto initLuaClasses = FindUniqueIn(image.code, InitLuaClassesPattern, "InitLuaClasses");
			if (!initLuaClasses)
				return std::unexpected(initLuaClasses.error());
			if (!ReferencesString(image, *initLuaClasses, InitLuaClassesError))
				return std::unexpected("InitLuaClasses doesn't report class errors as expected");
			binary.initLuaClasses = *initLuaClasses;
			binary.luaInterfaceGlobal = RelativeTarget(*initLuaClasses + Signature::Parse(InitLuaClassesPattern)->Size());

			auto vphysicsUpdate = FindUniqueIn(image.code, VPhysicsUpdatePattern, "CBaseEntity::VPhysicsUpdate");
			if (!vphysicsUpdate)
				return std::unexpected(vphysicsUpdate.error());
			if (!ReferencesString(image, *vphysicsUpdate, VPhysicsUpdateWarning))
				return std::unexpected("CBaseEntity::VPhysicsUpdate doesn't warn about vphysics positions as expected");
			binary.vphysicsUpdate = *vphysicsUpdate;

			auto calcAbsolute = FindUniqueIn(image.code, CalcAbsolutePositionPattern, "CBaseEntity::CalcAbsolutePosition");
			if (!calcAbsolute)
				return std::unexpected(calcAbsolute.error());
			if (ReadAt<std::int32_t>(*calcAbsolute + CalcAbsoluteFlagsDisplacement) != static_cast<std::int32_t>(binary.engineFlagsOffset))
				return std::unexpected("CBaseEntity::CalcAbsolutePosition doesn't test m_iEFlags");
			std::span<const std::byte> calcAbsoluteBody{reinterpret_cast<const std::byte*>(*calcAbsolute), CalcAbsoluteReach};
			auto localMatrix = FindUniqueIn(calcAbsoluteBody, LocalMatrixPattern, "CBaseEntity::CalcAbsolutePosition's AngleMatrix");
			if (!localMatrix)
				return std::unexpected(localMatrix.error());
			auto parentMatrix = FindUniqueIn(calcAbsoluteBody, ParentMatrixPattern, "CBaseEntity::CalcAbsolutePosition's ConcatTransforms");
			if (!parentMatrix)
				return std::unexpected(parentMatrix.error());
			auto angleMatrix = CallTarget(*localMatrix + AngleMatrixCall);
			auto parentToWorld = CallTarget(*parentMatrix + ParentToWorldCall);
			auto concat = CallTarget(*parentMatrix + ConcatTransformsCall);
			if (!angleMatrix || !parentToWorld || !concat)
				return std::unexpected("CBaseEntity::CalcAbsolutePosition doesn't call what it should");
			binary.calcAbsolutePosition = *calcAbsolute;
			binary.localAnglesOffset = ReadAt<std::int32_t>(*localMatrix + LocalRotationDisplacement);
			binary.angleMatrix = *angleMatrix;
			binary.parentToWorldTransform = *parentToWorld;
			binary.concatTransforms = *concat;

			return binary;
		}
	}
}
