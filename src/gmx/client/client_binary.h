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
		/// CHLClient::FrameStageNotify, LevelInitPreEntity, LevelShutdown
		std::uintptr_t frameStageNotify = 0;
		std::uintptr_t levelInitPreEntity = 0;
		std::uintptr_t levelShutdown = 0;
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
		/// CEffectData's m_vOrigin and m_vStart
		std::ptrdiff_t effectOrigin = 0;
		std::ptrdiff_t effectStart = 0;
		/// m_vecViewOffset, which C_BaseEntity::EyePosition adds to GetAbsOrigin
		std::ptrdiff_t viewOffset = 0;
		/// The plane Entity:SetRenderClipPlane keeps: its normal and its distance
		std::ptrdiff_t renderClipNormal = 0;
		std::ptrdiff_t renderClipDistance = 0;

		/// The global holding the client's IMaterialSystem, its GetRenderContext slot and IMatRenderContext::GetMatrix's
		std::uintptr_t materialSystemGlobal = 0;
		int getRenderContextSlot = 0;
		int getMatrixSlot = 0;

		/// C_BaseAnimating's IClientRenderable::SetupBones, and where that base is in an entity
		std::uintptr_t setupBones = 0;
		std::ptrdiff_t renderable = 0;
		/// C_BaseAnimating: m_CachedBoneData's matrices and how many, m_pIk
		std::ptrdiff_t boneCache = 0;
		std::ptrdiff_t boneCount = 0;
		std::ptrdiff_t ik = 0;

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

	/// C_BaseEntity's slots for GetRefEHandle, GetAbsOrigin, GetPredDescMap
	inline constexpr int GetRefEHandleSlot = 2;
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
	/// IMatRenderContext's AddRef and Release, which Lua's bindings call around using it, and MaterialMatrixMode_t's
	/// MATERIAL_VIEW, MATERIAL_PROJECTION and MATERIAL_MODEL
	inline constexpr int RenderContextAddRefSlot = 0;
	inline constexpr int RenderContextReleaseSlot = 1;
	inline constexpr int MaterialView = 0;
	inline constexpr int MaterialProjection = 1;
	inline constexpr int MaterialModel = 10;
	/// NUM_ENT_ENTRIES: networked entities first (MAX_EDICTS of them), then client-only ones
	inline constexpr int EntityEntries = 1 << 14;
	inline constexpr int NetworkedEntries = 1 << 13;
	inline constexpr std::uint32_t InvalidHandle = 0xFFFFFFFF;
}
