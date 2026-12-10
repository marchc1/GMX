#include "gmx/vphysics/vphysics_binary.h"

#include "gmx/memory/code.h"
#include "gmx/vphysics/vphysics_binary_sites.h"

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// How far into a function its second signature can be
		constexpr std::size_t FunctionReach = 0x100;
		/// GCC's GetPositionMatrix makes its call at +0x1D
		constexpr std::size_t GetPositionMatrixReach = 0x30;

		using Error = std::optional<std::string>;

		std::span<const std::byte> After(std::uintptr_t start, const ModuleImage& image)
		{
			auto codeEnd = reinterpret_cast<std::uintptr_t>(image.code.data() + image.code.size());
			return {reinterpret_cast<const std::byte*>(start), std::min<std::size_t>(FunctionReach, codeEnd - start)};
		}

		template <class T>
		Error Take(T& out, const Found& found, std::string_view name)
		{
			auto value = found.Capture<T>(name);
			if (!value)
				return value.error();
			out = *value;
			return std::nullopt;
		}

		/// A rel32 capture of a call's target
		template <class Fn>
		Error TakeCall(Fn& out, const Found& found, std::string_view name)
		{
			auto target = found.Capture<std::uintptr_t>(name);
			if (!target)
				return target.error();
			out = reinterpret_cast<Fn>(*target);
			return std::nullopt;
		}
	}

	std::expected<VPhysicsBinary, std::string> VPhysicsBinary::Find(const ModuleImage& image)
	{
		auto getPosition = sites::GetPosition.Resolve(image);
		if (!getPosition)
			return std::unexpected(getPosition.error());
		auto getPositionAngles = sites::GetPositionAngles.ResolveIn(After(getPosition->Address(), image));
		if (!getPositionAngles)
			return std::unexpected(getPositionAngles.error());
		auto setPosition = sites::SetPosition.Resolve(image);
		if (!setPosition)
			return std::unexpected(setPosition.error());
		auto setPositionBeam = sites::SetPositionBeam.ResolveIn(After(setPosition->Address(), image));
		if (!setPositionBeam)
			return std::unexpected(setPositionBeam.error());

		auto collisionsEnabledFlag = sites::CollisionsEnabledFlag.Get();
		auto getPositionSlot = sites::GetPositionSlot.Get();
		auto getGameDataSlot = sites::GetGameDataSlot.Get();
		if (!collisionsEnabledFlag || !getPositionSlot || !getGameDataSlot)
			return std::unexpected(!collisionsEnabledFlag ? collisionsEnabledFlag.error()
				: !getPositionSlot                         ? getPositionSlot.error()
														   : getGameDataSlot.error());

		VPhysicsBinary binary;
		std::ptrdiff_t setPositionIvpObject = 0;
		for (Error error : {
				 TakeCall(binary.getObjectMatrix, *getPosition, "objectMatrix"),
				 TakeCall(binary.matrixToAngles, *getPositionAngles, "matrixToAngles"),
				 TakeCall(binary.anglesToQuaternion, *setPositionBeam, "anglesToQuaternion"),
				 TakeCall(binary.beamToPosition, *setPositionBeam, "beam"),
				 Take(binary.ivpObjectOffset, *getPosition, "ivpObject"),
				 Take(binary.shadowControllerOffset, *setPosition, "shadowController"),
				 Take(binary.updateShadowSlot, *setPosition, "updateShadow"),
				 Take(binary.ivpFlagsOffset, *setPositionBeam, "ivpFlags"),
				 Take(binary.enableCollisionsSlot, *setPositionBeam, "enableCollisions"),
				 Take(setPositionIvpObject, *setPositionBeam, "ivpObject"),
			 })
		{
			if (error)
				return std::unexpected(*error);
		}
		binary.collisionsEnabledFlag = *collisionsEnabledFlag;

		if (setPositionIvpObject != binary.ivpObjectOffset)
			return std::unexpected(std::format("GetPosition and SetPosition disagree on the IVP object offset ({:#x} vs {:#x})",
				binary.ivpObjectOffset, setPositionIvpObject));

		if (binary.updateShadowSlot % 8 != 0 || binary.enableCollisionsSlot % 8 != 0)
			return std::unexpected("vtable slots aren't pointer aligned");

		binary.getPosition = reinterpret_cast<GetPositionFn>(getPosition->Address());
		binary.setPosition = reinterpret_cast<SetPositionFn>(setPosition->Address());

		// CPhysicsObject's vtable is the one place holding GetPosition at its slot
		std::size_t positionSlot = static_cast<std::size_t>(*getPositionSlot);
		std::vector<std::uintptr_t> vtables;
		auto image64 = reinterpret_cast<const std::uintptr_t*>(image.image.data());
		for (std::size_t i = positionSlot; i < image.image.size() / sizeof(std::uintptr_t); ++i)
		{
			if (image64[i] == getPosition->Address())
				vtables.push_back(reinterpret_cast<std::uintptr_t>(&image64[i - positionSlot]));
		}
		if (vtables.size() != 1)
			return std::unexpected(std::format("{} vtables hold GetPosition, expected one", vtables.size()));

		binary.objectVTable = reinterpret_cast<const std::uintptr_t*>(vtables.front());

		// the slot after GetPosition, and the same object matrix
		auto getPositionMatrix = reinterpret_cast<const std::uintptr_t*>(vtables.front())[positionSlot + 1];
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
		auto setPositionMatrix = reinterpret_cast<const std::uintptr_t*>(vtables.front())[positionSlot - 1];
		auto conversions = sites::SetPositionMatrixConversions.ResolveIn(After(setPositionMatrix, image));
		if (!conversions)
			return std::unexpected(conversions.error());
		for (Error error : {
				 TakeCall(binary.hlMatrixToIvp, *conversions, "hlMatrixToIvp"),
				 TakeCall(binary.matrixToQuaternion, *conversions, "matrixToQuaternion"),
			 })
		{
			if (error)
				return std::unexpected(*error);
		}
		binary.setPositionMatrix = reinterpret_cast<SetPositionMatrixFn>(setPositionMatrix);

		auto getGameData = reinterpret_cast<const std::uintptr_t*>(vtables.front())[*getGameDataSlot];
		auto codeStart = reinterpret_cast<std::uintptr_t>(image.code.data());
		if (getGameData < codeStart || getGameData >= codeStart + image.code.size())
			return std::unexpected("CPhysicsObject::GetGameData doesn't look as expected");
		auto gameData = sites::GetGameData.ResolveAt(getGameData);
		if (!gameData)
			return std::unexpected(gameData.error());
		if (auto error = Take(binary.gameDataOffset, *gameData, "gameData"))
			return std::unexpected(*error);

		auto coreOrigins = sites::CoreOrigins.Resolve(image);
		if (!coreOrigins)
			return std::unexpected(coreOrigins.error());
		auto corePositions = sites::CorePositions.Resolve(image);
		if (!corePositions)
			return std::unexpected(corePositions.error());
		std::ptrdiff_t secondCore = 0;
		for (Error error : {
				 Take(binary.coreOffset, *coreOrigins, "core"),
				 Take(binary.coreOriginOffset, *coreOrigins, "origin"),
				 Take(binary.corePositionOffset, *corePositions, "position"),
				 Take(secondCore, *coreOrigins, "secondCore"),
			 })
		{
			if (error)
				return std::unexpected(*error);
		}
		if (secondCore != binary.coreOffset)
			return std::unexpected("IVP_Core origins read two different core offsets");

		return binary;
	}
}
