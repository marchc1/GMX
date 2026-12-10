#include "gmx/server/server_binary.h"

#include "gmx/memory/code.h"
#include "gmx/server/datadesc.h"
#include "gmx/server/server_binary_sites.h"

#include <format>
#include <span>

namespace gmx::server
{
	namespace
	{
		constexpr const char* InitLuaClassesError = "Error initializing class %s\n";
		constexpr const char* VPhysicsUpdateWarning = "Ignoring unreasonable position (%f,%f,%f) from vphysics! (entity %s)\n";
		/// How far into CalcAbsolutePosition its AngleMatrix and ConcatTransforms are
		constexpr std::size_t CalcAbsoluteReach = 0x100;

		/// Whether code within reach of function (server_binary_sites.h) loads the address of this string (lea reg, [rip + text])
		bool ReferencesString(const ModuleImage& image, std::uintptr_t function, std::string_view text)
		{
			auto reach = sites::StringReach.Get();
			if (!reach)
				return false;
			std::string_view haystack(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			auto found = haystack.find(std::string(text) + '\0');
			if (found == std::string_view::npos)
				return false;
			auto target = image.base + found;

			for (auto at = function; at + 7 <= function + *reach; ++at)
			{
				auto rex = ReadAt<std::uint8_t>(at);
				if ((rex & 0xFB) == 0x48 && ReadAt<std::uint8_t>(at + 1) == 0x8D && (ReadAt<std::uint8_t>(at + 2) & 0xC7) == 0x05 &&
					RelativeTarget(at + 3) == target)
					return true;
			}
			return false;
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
			ServerBinary binary;

			auto onAdd = sites::OnAddEntity.Resolve(image);
			if (!onAdd)
				return std::unexpected(onAdd.error());
			auto onRemove = sites::OnRemoveEntity.Resolve(image);
			if (!onRemove)
				return std::unexpected(onRemove.error());
			auto gameFrame = sites::GameFrame.Resolve(image);
			if (!gameFrame)
				return std::unexpected(gameFrame.error());

			binary.onAddEntity = onAdd->Address();
			binary.onRemoveEntity = onRemove->Address();
			binary.gameFrame = gameFrame->Address();

			// the byte after each pattern's `call [rax + slot]`
			auto addSlot = onAdd->Capture<std::uint8_t>("slot");
			auto removeSlot = onRemove->Capture<std::uint8_t>("slot");
			if (!addSlot || !removeSlot)
				return std::unexpected(!addSlot ? addSlot.error() : removeSlot.error());
			if (*addSlot != *removeSlot)
				return std::unexpected(std::format("GetBaseEntity is slot {:#x} in OnAddEntity but {:#x} in OnRemoveEntity", *addSlot, *removeSlot));
			binary.getBaseEntitySlot = *addSlot;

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

			auto initLuaClasses = sites::InitLuaClasses.Resolve(image);
			if (!initLuaClasses)
				return std::unexpected(initLuaClasses.error());
			// MSVC inlines CLuaClass::InitClasses into it, GCC calls it: g_Lua and the class errors are there
			auto initClassesCalled = sites::InitClassesCalled.Get();
			if (!initClassesCalled)
				return std::unexpected(initClassesCalled.error());
			auto classes = initLuaClasses;
			if (*initClassesCalled)
			{
				auto initClassesAt = initLuaClasses->Capture<std::uintptr_t>("initClasses");
				if (!initClassesAt)
					return std::unexpected(initClassesAt.error());
				classes = sites::InitClasses.ResolveAt(*initClassesAt);
				if (!classes)
					return std::unexpected(classes.error());
			}
			if (!ReferencesString(image, classes->Address(), InitLuaClassesError))
				return std::unexpected("InitLuaClasses doesn't report class errors as expected");
			auto luaInterface = classes->Capture<std::uintptr_t>("lua");
			if (!luaInterface)
				return std::unexpected(luaInterface.error());
			binary.initLuaClasses = initLuaClasses->Address();
			binary.luaInterfaceGlobal = *luaInterface;

			auto vphysicsUpdate = sites::VPhysicsUpdate.Resolve(image);
			if (!vphysicsUpdate)
				return std::unexpected(vphysicsUpdate.error());
			if (!ReferencesString(image, vphysicsUpdate->Address(), VPhysicsUpdateWarning))
				return std::unexpected("CBaseEntity::VPhysicsUpdate doesn't warn about vphysics positions as expected");
			binary.vphysicsUpdate = vphysicsUpdate->Address();

			auto calcAbsolute = sites::CalcAbsolutePosition.Resolve(image);
			if (!calcAbsolute)
				return std::unexpected(calcAbsolute.error());
			auto flags = calcAbsolute->Capture<std::int32_t>("flags");
			if (!flags || *flags != static_cast<std::int32_t>(binary.engineFlagsOffset))
				return std::unexpected("CBaseEntity::CalcAbsolutePosition doesn't test m_iEFlags");
			std::span<const std::byte> calcAbsoluteBody{reinterpret_cast<const std::byte*>(calcAbsolute->Address()), CalcAbsoluteReach};
			auto localMatrix = sites::LocalMatrix.ResolveIn(calcAbsoluteBody);
			if (!localMatrix)
				return std::unexpected(localMatrix.error());
			auto parentMatrix = sites::ParentMatrix.ResolveIn(calcAbsoluteBody);
			if (!parentMatrix)
				return std::unexpected(parentMatrix.error());
			auto localAngles = localMatrix->Capture<std::int32_t>("angles");
			auto angleMatrix = localMatrix->Capture<std::uintptr_t>("angleMatrix");
			auto parentToWorld = parentMatrix->Capture<std::uintptr_t>("parentToWorld");
			auto concat = parentMatrix->Capture<std::uintptr_t>("concat");
			if (!localAngles || !angleMatrix || !parentToWorld || !concat)
				return std::unexpected("CBaseEntity::CalcAbsolutePosition doesn't call what it should");
			binary.calcAbsolutePosition = calcAbsolute->Address();
			binary.localAnglesOffset = *localAngles;
			binary.angleMatrix = *angleMatrix;
			binary.parentToWorldTransform = *parentToWorld;
			binary.concatTransforms = *concat;

			return binary;
		}
	}
}
