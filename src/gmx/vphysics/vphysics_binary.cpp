#include "gmx/vphysics/vphysics_binary.h"

#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// CPhysicsObject::GetPosition, up to the matrix call
		constexpr const char* GetPositionStart =
			"48 89 5C 24 08 57 48 81 EC A0 00 00 00 48 8B 49 ?? 48 8B FA 48 8D 54 24 20 49 8B D8 E8 ?? ?? ?? ?? 48 85 FF";
		constexpr std::size_t GetPositionIvpObject = 16;
		constexpr std::size_t GetPositionMatrixCall = 28;

		// Its angles branch: if (angles) MatrixToAngles(&matrix, angles)
		constexpr const char* GetPositionAngles = "48 85 DB 74 ?? 48 8B D3 48 8D 4C 24 20 E8";
		constexpr std::size_t GetPositionAnglesCall = 13;

		// CPhysicsObject::SetPosition, up to the UpdateShadow call
		constexpr const char* SetPositionStart =
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 70 48 83 79 ?? 00 41 0F B6 E9 49 8B F0 "
			"48 8B FA 48 8B D9 74 ?? 48 8B 01 0F 57 C0 45 33 C9 F3 0F 11 44 24 20 FF 90 ?? ?? ?? ?? F3 0F 10 15";
		constexpr std::size_t SetPositionShadowController = 23;
		constexpr std::size_t SetPositionUpdateShadowSlot = 57;

		// Its tail: quaternion, the collisions check, EnableCollisions(false), beam
		constexpr const char* SetPositionBeam =
			"E8 ?? ?? ?? ?? 48 8B 4B ?? F7 41 ?? 00 01 00 00 74 ?? 40 84 ED 74 ?? 48 8B 03 33 D2 48 8B CB FF 50 ?? "
			"48 8B 4B ?? 4C 8D 44 24 30 45 33 C9 48 8D 54 24 50 E8";
		constexpr std::size_t SetPositionQuaternionCall = 0;
		constexpr std::size_t SetPositionIvpObject = 8;
		constexpr std::size_t SetPositionIvpFlags = 11;
		constexpr std::size_t SetPositionEnableCollisionsSlot = 33;
		constexpr std::size_t SetPositionBeamCall = 51;

		constexpr std::uint32_t CollisionsEnabledFlag = 0x100;

		// IPhysicsObject slots, MSVC order (the symbolled Linux vphysics less its second destructor)
		constexpr int GetPositionSlot = 47;
		constexpr std::size_t GetPositionMatrixReach = 0x20;
		// SetPositionMatrix: the matrix to IVP (lea rdx, [rsp+70h]; mov rcx, rdi), then its rotation to a quaternion
		constexpr const char* SetPositionMatrixConversions = "48 8D 54 24 70 48 8B CF E8 ?? ?? ?? ?? 48 8D 54 24 70 48 8D 4C 24 50 E8";
		constexpr std::size_t SetPositionMatrixToIvpCall = 8;
		constexpr std::size_t SetPositionMatrixQuaternionCall = 23;
		constexpr int GetGameDataSlot = 17;
		// mov rax, [rcx + gameData]; ret
		constexpr const char* GetGameData = "48 8B 41 ?? C3";
		constexpr std::size_t GetGameDataField = 3;

		// A constraint system's penetration push reading a pair's cores and their matrix origins
		constexpr const char* CoreOrigins =
			"4C 8B BA ?? ?? ?? ?? 4C 8B 2C C1 48 8D 4C 24 ?? 4D 8B B5 ?? ?? ?? ?? F2 41 0F 10 86 ?? ?? ?? ?? F2 41 0F 5C 87";
		constexpr std::size_t CoreOriginsCore = 3;
		constexpr std::size_t CoreOriginsSecondCore = 19;
		constexpr std::size_t CoreOriginsOrigin = 28;

		// IVP_Cache_Object refresh adding up the core's position
		constexpr const char* CorePositions =
			"F2 0F 58 99 ?? ?? ?? ?? F2 0F 11 9B A0 00 00 00 48 8D 6B 40 F2 0F 11 93 A8 00 00 00 48 8B D5";
		constexpr std::size_t CorePositionsPosition = 4;

		// How far into a function its second signature can be
		constexpr std::size_t FunctionReach = 0x100;

		using Error = std::optional<std::string>;

		std::expected<std::uintptr_t, std::string> FindIn(std::span<const std::byte> code, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));

			auto offset = signature->FindUnique(code);
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));

			return reinterpret_cast<std::uintptr_t>(code.data()) + *offset;
		}

		std::span<const std::byte> After(std::uintptr_t start, const ModuleImage& image)
		{
			auto codeEnd = reinterpret_cast<std::uintptr_t>(image.code.data() + image.code.size());
			return {reinterpret_cast<const std::byte*>(start), std::min<std::size_t>(FunctionReach, codeEnd - start)};
		}

		template <class Fn>
		Error AssignCall(Fn& out, std::uintptr_t instruction)
		{
			auto target = CallTarget(instruction);
			if (!target)
				return target.error();
			out = reinterpret_cast<Fn>(*target);
			return std::nullopt;
		}

		struct Sites
		{
			std::uintptr_t getPosition = 0;
			std::uintptr_t getPositionAngles = 0;
			std::uintptr_t setPosition = 0;
			std::uintptr_t setPositionBeam = 0;
		};

		std::expected<Sites, std::string> FindSites(const ModuleImage& image)
		{
			Sites sites;

			auto getPosition = FindIn(image.code, GetPositionStart, "CPhysicsObject::GetPosition");
			if (!getPosition)
				return std::unexpected(getPosition.error());
			sites.getPosition = *getPosition;

			auto getPositionAngles = FindIn(After(sites.getPosition, image), GetPositionAngles, "GetPosition angles");
			if (!getPositionAngles)
				return std::unexpected(getPositionAngles.error());
			sites.getPositionAngles = *getPositionAngles;

			auto setPosition = FindIn(image.code, SetPositionStart, "CPhysicsObject::SetPosition");
			if (!setPosition)
				return std::unexpected(setPosition.error());
			sites.setPosition = *setPosition;

			auto setPositionBeam = FindIn(After(sites.setPosition, image), SetPositionBeam, "SetPosition beam");
			if (!setPositionBeam)
				return std::unexpected(setPositionBeam.error());
			sites.setPositionBeam = *setPositionBeam;

			return sites;
		}
	}

	std::expected<VPhysicsBinary, std::string> VPhysicsBinary::Find(const ModuleImage& image)
	{
		auto sites = FindSites(image);
		if (!sites)
			return std::unexpected(sites.error());

		VPhysicsBinary binary;
		for (Error error : {
				 AssignCall(binary.getObjectMatrix, sites->getPosition + GetPositionMatrixCall),
				 AssignCall(binary.matrixToAngles, sites->getPositionAngles + GetPositionAnglesCall),
				 AssignCall(binary.anglesToQuaternion, sites->setPositionBeam + SetPositionQuaternionCall),
				 AssignCall(binary.beamToPosition, sites->setPositionBeam + SetPositionBeamCall),
			 })
		{
			if (error)
				return std::unexpected(*error);
		}

		binary.ivpObjectOffset = ReadAt<std::uint8_t>(sites->getPosition + GetPositionIvpObject);
		binary.shadowControllerOffset = ReadAt<std::uint8_t>(sites->setPosition + SetPositionShadowController);
		binary.updateShadowSlot = ReadAt<std::int32_t>(sites->setPosition + SetPositionUpdateShadowSlot);
		binary.ivpFlagsOffset = ReadAt<std::uint8_t>(sites->setPositionBeam + SetPositionIvpFlags);
		binary.collisionsEnabledFlag = CollisionsEnabledFlag;
		binary.enableCollisionsSlot = ReadAt<std::uint8_t>(sites->setPositionBeam + SetPositionEnableCollisionsSlot);

		std::ptrdiff_t setPositionIvpObject = ReadAt<std::uint8_t>(sites->setPositionBeam + SetPositionIvpObject);
		if (setPositionIvpObject != binary.ivpObjectOffset)
			return std::unexpected(std::format("GetPosition and SetPosition disagree on the IVP object offset ({:#x} vs {:#x})",
				binary.ivpObjectOffset, setPositionIvpObject));

		if (binary.updateShadowSlot % 8 != 0 || binary.enableCollisionsSlot % 8 != 0)
			return std::unexpected("vtable slots aren't pointer aligned");

		binary.getPosition = reinterpret_cast<GetPositionFn>(sites->getPosition);
		binary.setPosition = reinterpret_cast<SetPositionFn>(sites->setPosition);

		// CPhysicsObject's vtable is the one place holding GetPosition at its slot
		std::vector<std::uintptr_t> vtables;
		auto image64 = reinterpret_cast<const std::uintptr_t*>(image.image.data());
		for (std::size_t i = GetPositionSlot; i < image.image.size() / sizeof(std::uintptr_t); ++i)
		{
			if (image64[i] == sites->getPosition)
				vtables.push_back(reinterpret_cast<std::uintptr_t>(&image64[i - GetPositionSlot]));
		}
		if (vtables.size() != 1)
			return std::unexpected(std::format("{} vtables hold GetPosition, expected one", vtables.size()));

		binary.objectVTable = reinterpret_cast<const std::uintptr_t*>(vtables.front());

		// the slot after GetPosition, and the same object matrix
		auto getPositionMatrix = reinterpret_cast<const std::uintptr_t*>(vtables.front())[GetPositionSlot + 1];
		bool sameMatrix = false;
		for (std::size_t at = 0; at + 5 <= GetPositionMatrixReach && !sameMatrix; ++at)
		{
			auto call = CallTarget(getPositionMatrix + at);
			sameMatrix = call && *call == reinterpret_cast<std::uintptr_t>(binary.getObjectMatrix);
		}
		if (!sameMatrix)
			return std::unexpected("CPhysicsObject::GetPositionMatrix doesn't look as expected");
		binary.getPositionMatrix = reinterpret_cast<GetPositionMatrixFn>(getPositionMatrix);

		// the slot before GetPosition
		auto setPositionMatrix = reinterpret_cast<const std::uintptr_t*>(vtables.front())[GetPositionSlot - 1];
		auto conversions = FindIn(After(setPositionMatrix, image), SetPositionMatrixConversions, "SetPositionMatrix conversions");
		if (!conversions)
			return std::unexpected(conversions.error());
		for (Error error : {
				 AssignCall(binary.hlMatrixToIvp, *conversions + SetPositionMatrixToIvpCall),
				 AssignCall(binary.matrixToQuaternion, *conversions + SetPositionMatrixQuaternionCall),
			 })
		{
			if (error)
				return std::unexpected(*error);
		}
		binary.setPositionMatrix = reinterpret_cast<SetPositionMatrixFn>(setPositionMatrix);

		auto getGameData = reinterpret_cast<const std::uintptr_t*>(vtables.front())[GetGameDataSlot];
		auto signature = Signature::Parse(GetGameData);
		auto codeStart = reinterpret_cast<std::uintptr_t>(image.code.data());
		if (getGameData < codeStart || getGameData >= codeStart + image.code.size() ||
			!signature->MatchesStartOf(After(getGameData, image)))
			return std::unexpected("CPhysicsObject::GetGameData doesn't look as expected");
		binary.gameDataOffset = ReadAt<std::uint8_t>(getGameData + GetGameDataField);

		auto coreOrigins = FindIn(image.code, CoreOrigins, "IVP_Core origins");
		if (!coreOrigins)
			return std::unexpected(coreOrigins.error());
		auto corePositions = FindIn(image.code, CorePositions, "IVP_Core position");
		if (!corePositions)
			return std::unexpected(corePositions.error());
		binary.coreOffset = ReadAt<std::int32_t>(*coreOrigins + CoreOriginsCore);
		binary.coreOriginOffset = ReadAt<std::int32_t>(*coreOrigins + CoreOriginsOrigin);
		binary.corePositionOffset = ReadAt<std::int32_t>(*corePositions + CorePositionsPosition);
		if (ReadAt<std::int32_t>(*coreOrigins + CoreOriginsSecondCore) != binary.coreOffset)
			return std::unexpected("IVP_Core origins read two different core offsets");

		return binary;
	}
}
