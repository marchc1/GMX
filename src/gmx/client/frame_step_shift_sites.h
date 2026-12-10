#pragma once

#include "gmx/patching/site.h"

#include <array>
#include <cstddef>
#include <string_view>

// client.dll's and engine.dll's sites for moving what's kept in world space when the frame moves (frame_step_shift.h)

namespace gmx::client::sites
{
	// client.dll

	/// CParticleMgr's constructor: its vtable, then the members it clears (0x180291c60)
	inline constexpr Site ParticleMgrCtor = Site("CParticleMgr::CParticleMgr")
		.WithSignature(Windows64, "33 D2 48 8D 05 ?? ?? ?? ?? 48 89 01 48 89 51 18 89 51 14");
	/// ParticleMgr()'s static: lea rbx, [g_ParticleMgr]; mov rcx, rbx; call the constructor (0x180295c4b). Every match is
	/// tried, so it's a pattern rather than a site
	inline constexpr Value<std::string_view> ParticleMgrStatic = Value<std::string_view>("ParticleMgr()'s static")
		.With(Windows64, "48 8D 1D {manager:rel32} 48 8B CB E8 {ctor:rel32}");
	/// ClientLeafSystem()->RenderableChanged(m_hRenderHandle), in CNewParticleEffect::DetectChanges (0x18029a2d0)
	inline constexpr Site RenderableChanged = Site("CNewParticleEffect::DetectChanges")
		.WithSignature(Windows64, "48 8B 0D {leafSystem:rel32} 0F B7 53 18 48 8B 01 FF 50 60");
	/// The slot's byte offset, read from a byte the search needs as it is
	inline constexpr std::size_t RenderableChangedSlotByte = 16;
	/// GetSortOrigin when the object keeps it: lea rax, [rcx + m_vSortOrigin]; ret
	inline constexpr Site StoredSortOrigin = Site("GetSortOrigin")
		.WithSignature(Windows64, "48 8D 81 {sortOrigin:i32} C3");
	inline constexpr Value<int> GetSortOriginSlot = Value<int>("IParticleEffect::GetSortOrigin slot").With(Windows64, 9);

	// Code that reads the fields below the way they're laid out here. Each only has to be there, so they're patterns
	// rather than sites

	// UpdateAllEffects (0x180297ec0): m_bUpdatingEffects, then m_Effects' elements, a binding's flags
	inline constexpr Value<std::string_view> UpdateAllEffectsLayout = Value<std::string_view>("CParticleMgr::UpdateAllEffects")
		.With(Windows64, "C6 47 32 01 66 3B C5 0F 84 ?? ?? ?? ?? 48 8B 4F 38");
	inline constexpr Value<std::string_view> UpdateAllEffectsBindingLayout =
		Value<std::string_view>("CParticleMgr::UpdateAllEffects").With(Windows64, "0F B7 F0 48 03 F6 48 8B 1C F1 8B 83 A8 00 00 00 A8 01");
	// m_Materials' elements, each CEffectMaterial's sentinel particle and its next
	inline constexpr Value<std::string_view> RecalculateBoundingBoxLayout =
		Value<std::string_view>("CParticleEffectBinding::RecalculateBoundingBox")
			.With(Windows64,
				"4C 8B 83 F0 00 00 00 0F 1F 80 00 00 00 00 0F B7 D0 48 03 D2 49 8B 04 D0 48 8B 48 10 48 83 C0 08 48 3B C8");
	// CNewParticleEffect's m_pPrev and m_pNext (0x180296510)
	inline constexpr Value<std::string_view> RemoveEffectLayout = Value<std::string_view>("CParticleMgr::RemoveEffect")
		.With(Windows64, "48 8B 8B D0 21 00 00 33 D2 48 85 C9 74 ?? 48 8B 83 C8 21 00 00");
	// m_nActiveParticles; the XYZ stride and pointer (0x18043ce30)
	inline constexpr Value<std::string_view> RecomputeBoundsLayout = Value<std::string_view>("CParticleCollection::RecomputeBounds")
		.With(Windows64, "48 8B C4 48 81 EC E8 00 00 00 44 8B 59 3C 45 85 DB 0F 84");
	inline constexpr Value<std::string_view> RecomputeBoundsAttributesLayout =
		Value<std::string_view>("CParticleCollection::RecomputeBounds").With(Windows64, "4C 8B 81 20 1F 00 00 4C 8B 89 20 1D 00 00");
	// 64 points of 0x50 from +0x80 (0x18029b150)
	inline constexpr Value<std::string_view> SetControlPointLayout = Value<std::string_view>("CParticleCollection::SetControlPoint")
		.With(Windows64, "48 63 FA 49 8B F0 48 8B D9 83 FF 3F 77 ?? 41 8B 00 4C 8D 0C BF 4D 03 C9 42 89 84 C9 80 00 00 00");
	// FBEAM_FOREVER, then Beam_t's next (0x1802f9e20)
	inline constexpr Value<std::string_view> UpdateTempEntBeamsLayout = Value<std::string_view>("CViewRenderBeams::UpdateTempEntBeams")
		.With(Windows64, "F7 43 4C 00 40 00 00 48 8B 7B 40");

	// CParticleMgr: m_Effects (CUtlLinkedList<CParticleEffectBinding*, unsigned short>), then m_NewEffects
	inline constexpr Value<std::ptrdiff_t> ParticleMgrEffectsElements =
		Value<std::ptrdiff_t>("CParticleMgr: m_Effects' elements").With(Windows64, 0x38);
	inline constexpr Value<std::ptrdiff_t> ParticleMgrEffectsHead =
		Value<std::ptrdiff_t>("CParticleMgr: m_Effects' head").With(Windows64, 0x48);
	inline constexpr Value<std::ptrdiff_t> ParticleMgrNewEffectsHead =
		Value<std::ptrdiff_t>("CParticleMgr: m_NewEffects' head").With(Windows64, 0x60);
	/// A CUtlLinkedList element: the value, then the previous and next indices
	inline constexpr Value<std::ptrdiff_t> LinkedListElementSize =
		Value<std::ptrdiff_t>("CUtlLinkedList element's size").With(Windows64, 0x10);
	inline constexpr Value<std::ptrdiff_t> LinkedListElementNext =
		Value<std::ptrdiff_t>("CUtlLinkedList element: m_Next").With(Windows64, 0xa);

	// CParticleEffectBinding
	inline constexpr Value<std::array<std::ptrdiff_t, 3>> BindingLocalTransformTranslation =
		Value<std::array<std::ptrdiff_t, 3>>("CParticleEffectBinding: m_LocalSpaceTransform's translation")
			.With(Windows64, {0x24, 0x34, 0x44});
	inline constexpr Value<std::ptrdiff_t> BindingLocalTransformIdentity =
		Value<std::ptrdiff_t>("CParticleEffectBinding: m_bLocalSpaceTransformIdentity").With(Windows64, 0x58);
	inline constexpr Value<std::ptrdiff_t> BindingMin = Value<std::ptrdiff_t>("CParticleEffectBinding: m_Min").With(Windows64, 0x5c);
	inline constexpr Value<std::ptrdiff_t> BindingMax = Value<std::ptrdiff_t>("CParticleEffectBinding: m_Max").With(Windows64, 0x68);
	inline constexpr Value<std::ptrdiff_t> BindingSim = Value<std::ptrdiff_t>("CParticleEffectBinding: m_pSim").With(Windows64, 0x98);
	inline constexpr Value<std::ptrdiff_t> BindingMaterialsElements =
		Value<std::ptrdiff_t>("CParticleEffectBinding: m_Materials' elements").With(Windows64, 0xf0);
	inline constexpr Value<std::ptrdiff_t> BindingMaterialsHead =
		Value<std::ptrdiff_t>("CParticleEffectBinding: m_Materials' head").With(Windows64, 0x100);
	/// CEffectMaterial's sentinel particle. A particle's next and its m_Pos
	inline constexpr Value<std::ptrdiff_t> EffectMaterialSentinel =
		Value<std::ptrdiff_t>("CEffectMaterial: m_Particles").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> ParticleNext = Value<std::ptrdiff_t>("Particle: m_pNext").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> ParticlePosition = Value<std::ptrdiff_t>("Particle: m_Pos").With(Windows64, 0x18);

	// CNewParticleEffect
	inline constexpr Value<std::ptrdiff_t> NewEffectRenderHandle =
		Value<std::ptrdiff_t>("CNewParticleEffect: m_hRenderHandle").With(Windows64, 0x18);
	inline constexpr Value<std::ptrdiff_t> NewEffectCollection =
		Value<std::ptrdiff_t>("CNewParticleEffect: its CParticleCollection").With(Windows64, 0x20);
	inline constexpr Value<std::ptrdiff_t> NewEffectNext = Value<std::ptrdiff_t>("CNewParticleEffect: m_pNext").With(Windows64, 0x21c8);

	// CParticleCollection
	inline constexpr Value<std::ptrdiff_t> CollectionActiveParticles =
		Value<std::ptrdiff_t>("CParticleCollection: m_nActiveParticles").With(Windows64, 0x3c);
	inline constexpr Value<std::ptrdiff_t> CollectionDefinition =
		Value<std::ptrdiff_t>("CParticleCollection: m_pDef").With(Windows64, 0x60);
	inline constexpr Value<std::ptrdiff_t> CollectionControlPoints =
		Value<std::ptrdiff_t>("CParticleCollection: m_ControlPoints").With(Windows64, 0x80);
	inline constexpr Value<std::ptrdiff_t> ControlPointSize = Value<std::ptrdiff_t>("CParticleControlPoint's size").With(Windows64, 0x50);
	/// m_Position, m_PrevPosition
	inline constexpr Value<std::array<std::ptrdiff_t, 2>> ControlPointPositions =
		Value<std::array<std::ptrdiff_t, 2>>("CParticleControlPoint: m_Position, m_PrevPosition").With(Windows64, {0x0, 0xc});
	/// m_ControlPointHitBoxes: the previous boxes' count and pointer. Then a box's transform translation
	inline constexpr Value<std::ptrdiff_t> CollectionHitBoxes =
		Value<std::ptrdiff_t>("CParticleCollection: m_ControlPointHitBoxes").With(Windows64, 0x1480);
	inline constexpr Value<std::ptrdiff_t> HitBoxesSize = Value<std::ptrdiff_t>("CModelHitBoxesInfo's size").With(Windows64, 0x20);
	inline constexpr Value<std::ptrdiff_t> HitBoxesPreviousCount =
		Value<std::ptrdiff_t>("CModelHitBoxesInfo: m_nNumPrevHitBoxes").With(Windows64, 0xc);
	inline constexpr Value<std::ptrdiff_t> HitBoxesPrevious =
		Value<std::ptrdiff_t>("CModelHitBoxesInfo: m_pPrevBoxes").With(Windows64, 0x18);
	inline constexpr Value<std::ptrdiff_t> HitBoxSize = Value<std::ptrdiff_t>("ModelHitBoxInfo_t's size").With(Windows64, 0x48);
	inline constexpr Value<std::array<std::ptrdiff_t, 3>> HitBoxTranslation =
		Value<std::array<std::ptrdiff_t, 3>>("ModelHitBoxInfo_t: m_Transform's translation").With(Windows64, {0x24, 0x34, 0x44});
	inline constexpr Value<std::ptrdiff_t> CollectionChildNext =
		Value<std::ptrdiff_t>("CParticleCollection: m_pNext").With(Windows64, 0x1c88);
	inline constexpr Value<std::ptrdiff_t> CollectionChildrenHead =
		Value<std::ptrdiff_t>("CParticleCollection: m_Children's head").With(Windows64, 0x1cc0);
	inline constexpr Value<std::ptrdiff_t> CollectionCenter =
		Value<std::ptrdiff_t>("CParticleCollection: m_Center").With(Windows64, 0x1cc8);
	inline constexpr Value<std::ptrdiff_t> CollectionBoundsValid =
		Value<std::ptrdiff_t>("CParticleCollection: m_bBoundsValid").With(Windows64, 0x1cd4);
	inline constexpr Value<std::ptrdiff_t> CollectionMinBounds =
		Value<std::ptrdiff_t>("CParticleCollection: m_MinBounds").With(Windows64, 0x1cd8);
	inline constexpr Value<std::ptrdiff_t> CollectionMaxBounds =
		Value<std::ptrdiff_t>("CParticleCollection: m_MaxBounds").With(Windows64, 0x1ce4);
	inline constexpr Value<std::ptrdiff_t> CollectionHighestControlPoint =
		Value<std::ptrdiff_t>("CParticleCollection: m_nHighestCP").With(Windows64, 0x1cf0);
	inline constexpr Value<std::ptrdiff_t> CollectionAttributes =
		Value<std::ptrdiff_t>("CParticleCollection: m_pParticleAttributes").With(Windows64, 0x1d20);
	inline constexpr Value<std::ptrdiff_t> CollectionInitialAttributes =
		Value<std::ptrdiff_t>("CParticleCollection: m_pParticleInitialAttributes").With(Windows64, 0x1e20);
	inline constexpr Value<std::ptrdiff_t> CollectionStrides =
		Value<std::ptrdiff_t>("CParticleCollection: m_nParticleFloatStrides").With(Windows64, 0x1f20);
	inline constexpr Value<std::ptrdiff_t> CollectionInitialStrides =
		Value<std::ptrdiff_t>("CParticleCollection: m_nParticleInitialFloatStrides").With(Windows64, 0x2020);
	/// The definition's flag RecomputeBounds skips bounds for. Taken as particles not in world space
	inline constexpr Value<std::ptrdiff_t> DefinitionScreenSpace =
		Value<std::ptrdiff_t>("CParticleSystemDefinition: screen space flag").With(Windows64, 0x229);

	// CViewRenderBeams and Beam_t
	inline constexpr Value<std::ptrdiff_t> BeamsActive = Value<std::ptrdiff_t>("CViewRenderBeams: m_pActiveBeams").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> BeamNext = Value<std::ptrdiff_t>("Beam_t: next").With(Windows64, 0x40);
	inline constexpr Value<std::ptrdiff_t> BeamAttachments = Value<std::ptrdiff_t>("Beam_t: attachment").With(Windows64, 0x54);
	inline constexpr Value<std::ptrdiff_t> BeamTrail = Value<std::ptrdiff_t>("Beam_t: trail").With(Windows64, 0x388);
	/// BeamTrail_t: next, then its position
	inline constexpr Value<std::ptrdiff_t> BeamTrailOrigin = Value<std::ptrdiff_t>("BeamTrail_t: org").With(Windows64, 0x10);

	// engine.dll

	/// S_AllocChannel's static channels from MAX_DYNAMIC_CHANNELS: mov eax, 64, then lea rcx, [channels[64].sfx] (0x180039830)
	inline constexpr Site Channels = Site("S_AllocChannel")
		.WithSignature(Windows64, "B8 40 00 00 00 3B D0 7E ?? 48 8D 0D {channels:rel32} 48 39 39");
	/// The first static channel's index, read from bytes the search needs as they are
	inline constexpr std::size_t FirstStaticChannel = 1;
	/// against MAX_CHANNELS, then mov [total_channels], edx (0x180039852)
	inline constexpr Site TotalChannels = Site("S_AllocChannel")
		.WithSignature(Windows64,
			"81 FA 80 00 00 00 75 ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? E9 ?? ?? ?? ?? 3B C2 7D ?? 48 63 C8 EB ?? 48 8B CA FF C2 89 15 "
			"{totalChannels:rel32}");
	/// snd_dumpclientsounds reading a channel's origin y and x (0x18003c061). It only has to be there
	inline constexpr Value<std::string_view> ChannelOriginLayout = Value<std::string_view>("snd_dumpclientsounds")
		.With(Windows64, "F3 42 0F 2C B4 2F EC 00 00 00 F3 42 0F 2C BC 2F E8 00 00 00");
	inline constexpr Value<std::ptrdiff_t> ChannelSize = Value<std::ptrdiff_t>("channel_t's size").With(Windows64, 0x140);
	inline constexpr Value<std::ptrdiff_t> ChannelSfx = Value<std::ptrdiff_t>("channel_t: sfx").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> ChannelOrigin = Value<std::ptrdiff_t>("channel_t: origin").With(Windows64, 0xe8);
	/// every add pushing on s_pOverlays (7 of them), all of which are checked, so it's a pattern rather than a site
	inline constexpr Value<std::string_view> OverlayPush = Value<std::string_view>("an overlay push")
		.With(Windows64, "48 8B 05 {overlays:rel32} 48 89 43 10 8B 05 ?? ?? ?? ?? FF C8 48 89 1D");
	/// CIVDebugOverlay::GetFirst returns s_pOverlayText
	inline constexpr Site GetFirstText = Site("CIVDebugOverlay::GetFirst")
		.InVTable("CIVDebugOverlay")
		.WithSlot(Windows64, 11)
		.WithSignature(Windows64, "48 8B 05 {overlayText:rel32} C3");
	inline constexpr Value<std::ptrdiff_t> OverlayType = Value<std::ptrdiff_t>("OverlayBase_t: m_Type").With(Windows64, 0x0);
	inline constexpr Value<std::ptrdiff_t> OverlayNext = Value<std::ptrdiff_t>("OverlayBase_t: m_pNextOverlay").With(Windows64, 0x10);
	inline constexpr Value<std::ptrdiff_t> OverlayTextUseOrigin =
		Value<std::ptrdiff_t>("OverlayText_t: bUseOrigin").With(Windows64, 0xc);
	inline constexpr Value<std::ptrdiff_t> OverlayTextNext = Value<std::ptrdiff_t>("OverlayText_t: nextOverlayText").With(Windows64, 0x238);
}
