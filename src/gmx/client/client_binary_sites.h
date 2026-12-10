#pragma once

#include "gmx/patching/site.h"

#include <cstdint>
#include <string_view>

// client.dll's sites for what GMX uses of it (client_binary.h)

namespace gmx::client::sites
{
	inline constexpr Site FrameStageNotify = Site("CHLClient::FrameStageNotify")
		.InVTable("CHLClient")
		.WithSlot(Windows64, 35)
		.WithSignature(Windows64, "48 83 EC 28 89 15 ?? ?? ?? ?? 83 FA 06");
	inline constexpr Site LevelInitPreEntity = Site("CHLClient::LevelInitPreEntity")
		.InVTable("CHLClient")
		.WithSlot(Windows64, 5)
		.WithSignature(Windows64, "40 53 48 83 EC 40 80 3D ?? ?? ?? ?? 00 48 8B DA");
	/// client.dll 0x180208740 in 2026.09.17: returns at once unless the level-initialised flag LevelInitPreEntity checks
	/// is set, then clears it
	inline constexpr Site LevelShutdown = Site("CHLClient::LevelShutdown")
		.InVTable("CHLClient")
		.WithSlot(Windows64, 7)
		.WithSignature(Windows64, "40 57 48 83 EC 20 80 3D ?? ?? ?? ?? 00 48 8B F9 0F 84");

	/// Entity:SetLocalPos: GetEntity(1), GetVector(2), then SetLocalOrigin(entity, vector)
	inline constexpr Site SetLocalPosCall = Site("Entity:SetLocalPos")
		.WithSignature(Windows64, "B9 02 00 00 00 E8 ?? ?? ?? ?? 48 8B D0 48 8B CB E8 {setLocalOrigin:rel32}");
	/// compares m_vecOrigin first
	inline constexpr Site SetLocalOrigin = Site("C_BaseEntity::SetLocalOrigin")
		.WithSignature(Windows64, "48 89 5C 24 08 57 48 83 EC 20 F3 0F 10 81 {localOrigin:i32}");

	/// LocalPlayer's registration: its name, then its function
	inline constexpr Site LocalPlayerRegistration = Site("LocalPlayer's function")
		.WithSignature(Windows64, "48 8D 0D {function:rel32} 48 89 0D");
	/// LocalPlayer(): the lua interface's check, then C_BasePlayer::GetLocalPlayer
	inline constexpr Site LocalPlayerCall = Site("LocalPlayer()")
		.WithSignature(Windows64, "FF 90 90 01 00 00 E8 {getLocalPlayer:rel32}");

	/// GetAbsOrigin: Lua's m_RenderOrigin if it's set, else CalcAbsolutePosition and m_vecAbsOrigin
	inline constexpr Site GetAbsOrigin = Site("C_BaseEntity::GetAbsOrigin")
		.InVTable("C_BaseEntity")
		.WithSlot(Windows64, 9)
		.WithSignature(Windows64,
			"40 53 48 83 EC 20 80 B9 {renderOriginSet:i32} 00 48 8B D9 74 ?? 48 8D 81 {renderOrigin:i32} 48 83 C4 20 5B C3 "
			"E8 {calcAbsolute:rel32} 48 8D 83 {absOrigin:i32}");
	/// CalcAbsolutePosition: the move parent's handle, against INVALID_EHANDLE_INDEX
	inline constexpr Site MoveParent = Site("C_BaseEntity::CalcAbsolutePosition")
		.WithSignature(Windows64, "41 8B 86 {moveParent:i32} 83 F8 FF");

	/// C_BaseEntity::EyePosition (0x18016f900 in 2026.09.17)
	inline constexpr Site EyePosition = Site("C_BaseEntity::EyePosition")
		.InVTable("C_BaseEntity")
		.WithSlot(Windows64, 141);
	/// In it: GetViewOffset(), then GetAbsOrigin() added to it. viewOffsetSlot is the slot's byte offset
	inline constexpr Site EyePositionViewOffset = Site("C_BaseEntity::EyePosition")
		.WithSignature(Windows64,
			"48 8B 01 48 8B F2 48 8B D9 FF 90 {viewOffsetSlot:i32} 4C 8B 03 48 8B CB 48 8B F8 41 FF 50 48 F3 0F 10 07");
	/// GetViewOffset: lea rax, [rcx + m_vecViewOffset]; ret
	inline constexpr Site GetViewOffset = Site("C_BaseEntity::GetViewOffset")
		.WithSignature(Windows64, "48 8D 81 {viewOffset:i32} C3");

	/// C_BaseEntity::InitPredictable: once, m_pOriginalData and then the m_pIntermediateData[] it allocates
	inline constexpr Site PredictionData = Site("C_BaseEntity::InitPredictable")
		.WithSignature(Windows64,
			"48 83 BB {originalData:i32} 00 0F 85 ?? ?? ?? ?? 48 8B 03 B2 01 48 8B CB FF 90 ?? ?? ?? ?? 33 FF 48 39 BB");
	/// The first of them is taken, so it's a pattern rather than a site
	inline constexpr Value<std::string_view> IntermediateData =
		Value<std::string_view>("m_pIntermediateData in C_BaseEntity::InitPredictable").With(Windows64, "48 8D B3 {intermediateData:i32}");

	/// Entity:SetPos: GetVector(2), then the vector against the coordinate limit times 8
	inline constexpr Site CoordinateLimit = Site("Entity:SetPos's coordinate limit")
		.WithSignature(Windows64, "E8 ?? ?? ?? ?? F3 0F 10 05 {limit:rel32} 48 8B D8 F3 0F 59 05");

	/// physenv.GetGravity: the client's physenv, then its GetGravity
	inline constexpr Site PhysicsGravity = Site("physenv.GetGravity")
		.WithSignature(Windows64,
			"48 83 EC 38 48 8B D1 48 8B 49 78 48 8B 01 FF 90 90 01 00 00 48 8B 0D {physenv:rel32} 48 85 C9 75 ?? 33 C0");

	/// the same as the server's
	inline constexpr Site InitLuaClasses = Site("InitLuaClasses")
		.WithSignature(Windows64,
			"48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 89 5C 24 30 48 89 6C 24 38 33 ED "
			"48 89 74 24 40 48 89 7C 24 48 4C 89 74 24 20 44 8B F5 39 68 10 0F 8E ?? ?? ?? ?? 0F 1F 44 00 00 "
			"48 8B 00 41 8B CE 48 8B 3C C8 48 8B 0D {lua:rel32}");

	/// IClientRenderable's place in C_BaseAnimating. A plain number: InVTable takes it as one
	inline constexpr std::uint32_t AnimatingRenderableBase = 8;
	/// C_BaseAnimating's IClientRenderable::SetupBones (in 2026.09.17, client.dll 0x1801a4e80)
	inline constexpr Site SetupBones = Site("C_BaseAnimating::SetupBones")
		.InVTable("C_BaseAnimating", AnimatingRenderableBase)
		.WithSlot(Windows64, 16)
		.WithSignature(Windows64, "44 89 44 24 18 48 89 54 24 10 B8");
	/// the bones copied out at the end: the cache's count against nMaxBones, then its matrices
	inline constexpr Site SetupBonesCopy = Site("C_BaseAnimating::SetupBones' copy")
		.WithSignature(Windows64, "48 85 FF 74 ?? 4D 63 86 {boneCount:i32} 45 3B E0 0F 8C ?? ?? ?? ?? 49 8B 96 {boneCache:i32}");
	/// new CIKContext for a model with IK chains, into m_pIk
	inline constexpr Site SetupBonesIk = Site("C_BaseAnimating::SetupBones' m_pIk")
		.WithSignature(Windows64, "B9 ?? ?? 00 00 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B C8 E8 ?? ?? ?? ?? 49 89 86 {ik:i32}");

	// Entity:SetRenderClipPlane (client.dll 0x18012adc0 in 2026.09.17): the normal from GetVector(2) copied in, then
	// the distance from GetNumber(3)
	inline constexpr Site ClipNormal = Site("Entity:SetRenderClipPlane's normal")
		.WithSignature(Windows64, "BA 03 00 00 00 8B 08 89 8B {normal:i32} 8B 48 04 89 8B");
	inline constexpr Site ClipDistance = Site("Entity:SetRenderClipPlane's distance")
		.WithSignature(Windows64, "F3 0F 11 8B {distance:i32}");

	// cam.GetModelMatrix (0x1800bcc20): materials->GetRenderContext(), then GetMatrix(MATERIAL_MODEL, out). The slots are
	// byte offsets
	inline constexpr Site ModelMatrixRenderContext = Site("cam.GetModelMatrix's GetRenderContext")
		.WithSignature(Windows64, "48 8B 0D {materials:rel32} 48 8B 01 FF 90 {getRenderContext:i32} 48 8B D8");
	inline constexpr Site ModelMatrixGetMatrix = Site("cam.GetModelMatrix's GetMatrix")
		.WithSignature(Windows64, "BA 0A 00 00 00 48 8B CB FF 90 {getMatrix:i32}");

	// CEffectData:SetOrigin and SetStart (0x180131a20, 0x180131ba0): GetVector(2), copied into the data
	inline constexpr Site EffectDataStart = Site("CEffectData:SetStart")
		.WithSignature(Windows64, "B9 02 00 00 00 E8 ?? ?? ?? ?? 8B 08 89 4B {start:i8} 8B 48 04 89 4B ?? 8B 40 08 89 43");
	inline constexpr Site EffectDataOrigin = Site("CEffectData:SetOrigin")
		.WithSignature(Windows64, "B9 02 00 00 00 E8 ?? ?? ?? ?? 8B 08 89 0B 8B 48 04 89 4B 04 8B 40 08 89 43 08");
}
