#pragma once

#include "gmx/platform/module.h"

#include <cstdint>
#include <expected>
#include <string>

// What GMX uses of client.dll. It has no symbols: things are found from its RTTI and its Lua bindings, by name

namespace gmx::client
{
	struct ClientBinary
	{
		/// CHLClient::FrameStageNotify, LevelInitPreEntity
		std::uintptr_t frameStageNotify = 0;
		std::uintptr_t levelInitPreEntity = 0;
		/// C_BaseEntity::SetLocalOrigin
		std::uintptr_t setLocalOrigin = 0;
		/// C_BasePlayer::GetLocalPlayer
		std::uintptr_t getLocalPlayer = 0;
		/// InitLuaClasses, and the global holding the client's ILuaInterface
		std::uintptr_t initLuaClasses = 0;
		std::uintptr_t luaInterfaceGlobal = 0;

		/// C_BaseEntity: m_vecOrigin, m_vecAbsOrigin, the move parent's handle
		std::ptrdiff_t localOrigin = 0;
		std::ptrdiff_t absOrigin = 0;
		std::ptrdiff_t moveParent = 0;
		/// The origin Lua's m_RenderOrigin sets, and whether it's set
		std::ptrdiff_t renderOrigin = 0;
		std::ptrdiff_t renderOriginSet = 0;

		/// Prediction's copies of an entity's predicted fields: m_pOriginalData, m_pIntermediateData[]
		std::ptrdiff_t originalData = 0;
		std::ptrdiff_t intermediateData = 0;

		/// GMod's coordinate limit (16384), which "is this position reasonable" checks scale
		std::uintptr_t coordinateLimit = 0;
		/// The global holding the client's IPhysicsEnvironment
		std::uintptr_t physicsEnvironmentGlobal = 0;

		/// CInterpolatedVar<Vector>'s vtable, as m_iv_vecOrigin has it
		const void* vectorHistoryVTable = nullptr;

		static std::expected<ClientBinary, std::string> Find(const ModuleImage& image);
		/// Find once per process, before any patch has hooked what it checks
		static std::expected<ClientBinary, std::string> Shared(const ModuleImage& image);
	};

	/// IClientEntityList, from the loaded and started client.dll
	std::expected<void*, std::string> EntityList(const ModuleImage& image);

	/// C_BaseEntity's slots for GetAbsOrigin, GetPredDescMap
	inline constexpr int GetAbsOriginSlot = 9;
	inline constexpr int GetPredDescMapSlot = 15;
	/// MULTIPLAYER_BACKUP: m_pIntermediateData's slots
	inline constexpr int PredictionSlots = 90;

	/// IClientEntityList: GetClientEntity(index), GetClientEntityFromHandle(handle)
	inline constexpr int GetClientEntitySlot = 3;
	inline constexpr int GetClientEntityFromHandleSlot = 4;
	/// IPhysicsEnvironment::GetObjectList, IPhysicsObject::SetPosition and GetPosition
	inline constexpr int GetObjectListSlot = 47;
	inline constexpr int SetPositionSlot = 45;
	inline constexpr int GetPositionSlot = 47;
	/// NUM_ENT_ENTRIES: networked entities first, then client-only ones
	inline constexpr int EntityEntries = 1 << 14;
	inline constexpr std::uint32_t InvalidHandle = 0xFFFFFFFF;
}
