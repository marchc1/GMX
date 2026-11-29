#include "gmx/client/frame_step_shift.h"

#include "gmx/client/client_frame_patch.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <utility>
#include <vector>

namespace gmx::client
{
	namespace
	{
		// client.dll

		// CParticleMgr's constructor: its vtable, then the members it clears (0x180291c60)
		constexpr const char* ParticleMgrCtorPattern = "33 D2 48 8D 05 ?? ?? ?? ?? 48 89 01 48 89 51 18 89 51 14";
		// ParticleMgr()'s static: lea rbx, [g_ParticleMgr]; mov rcx, rbx; call the constructor (0x180295c4b)
		constexpr const char* ParticleMgrStaticPattern = "48 8D 1D ?? ?? ?? ?? 48 8B CB E8";
		constexpr std::size_t ParticleMgrStaticCall = 10;
		// ClientLeafSystem()->RenderableChanged(m_hRenderHandle), in CNewParticleEffect::DetectChanges (0x18029a2d0)
		constexpr const char* RenderableChangedPattern = "48 8B 0D ?? ?? ?? ?? 0F B7 53 18 48 8B 01 FF 50 60";
		constexpr std::size_t RenderableChangedSlotByte = 16;
		// GetSortOrigin when the object keeps it: lea rax, [rcx + m_vSortOrigin]; ret
		constexpr const char* StoredSortOriginPattern = "48 8D 81 ?? ?? ?? ?? C3";
		constexpr int GetSortOriginSlot = 9;

		/// Code that reads the fields below the way they're laid out here
		constexpr std::pair<const char*, const char*> ClientLayouts[] = {
			// UpdateAllEffects (0x180297ec0): m_bUpdatingEffects, then m_Effects' elements, a binding's flags
			{"C6 47 32 01 66 3B C5 0F 84 ?? ?? ?? ?? 48 8B 4F 38", "CParticleMgr::UpdateAllEffects"},
			{"0F B7 F0 48 03 F6 48 8B 1C F1 8B 83 A8 00 00 00 A8 01", "CParticleMgr::UpdateAllEffects"},
			// m_Materials' elements, each CEffectMaterial's sentinel particle and its next
			{"4C 8B 83 F0 00 00 00 0F 1F 80 00 00 00 00 0F B7 D0 48 03 D2 49 8B 04 D0 48 8B 48 10 48 83 C0 08 48 3B C8",
				"CParticleEffectBinding::RecalculateBoundingBox"},
			// CNewParticleEffect's m_pPrev and m_pNext (0x180296510)
			{"48 8B 8B D0 21 00 00 33 D2 48 85 C9 74 ?? 48 8B 83 C8 21 00 00", "CParticleMgr::RemoveEffect"},
			// m_nActiveParticles; the XYZ stride and pointer (0x18043ce30)
			{"48 8B C4 48 81 EC E8 00 00 00 44 8B 59 3C 45 85 DB 0F 84", "CParticleCollection::RecomputeBounds"},
			{"4C 8B 81 20 1F 00 00 4C 8B 89 20 1D 00 00", "CParticleCollection::RecomputeBounds"},
			// 64 points of 0x50 from +0x80 (0x18029b150)
			{"48 63 FA 49 8B F0 48 8B D9 83 FF 3F 77 ?? 41 8B 00 4C 8D 0C BF 4D 03 C9 42 89 84 C9 80 00 00 00",
				"CParticleCollection::SetControlPoint"},
			// FBEAM_FOREVER, then Beam_t's next (0x1802f9e20)
			{"F7 43 4C 00 40 00 00 48 8B 7B 40", "CViewRenderBeams::UpdateTempEntBeams"},
		};

		// CParticleMgr: m_Effects (CUtlLinkedList<CParticleEffectBinding*, unsigned short>), then m_NewEffects
		constexpr std::ptrdiff_t EffectsElements = 0x38;
		constexpr std::ptrdiff_t EffectsHead = 0x48;
		constexpr std::ptrdiff_t NewEffectsHead = 0x60;
		/// A CUtlLinkedList element: the value, then the previous and next indices
		constexpr std::ptrdiff_t ElementSize = 0x10;
		constexpr std::ptrdiff_t ElementNext = 0xa;
		constexpr std::uint16_t InvalidIndex = 0xFFFF;

		// CParticleEffectBinding
		constexpr std::ptrdiff_t LocalTransformTranslation[3] = {0x24, 0x34, 0x44};
		constexpr std::ptrdiff_t LocalTransformIdentity = 0x58;
		constexpr std::ptrdiff_t BindingMin = 0x5c;
		constexpr std::ptrdiff_t BindingMax = 0x68;
		constexpr std::ptrdiff_t BindingSim = 0x98;
		constexpr std::ptrdiff_t MaterialsElements = 0xf0;
		constexpr std::ptrdiff_t MaterialsHead = 0x100;
		/// CEffectMaterial's sentinel particle. A particle's next and its m_Pos
		constexpr std::ptrdiff_t MaterialSentinel = 0x8;
		constexpr std::ptrdiff_t ParticleNext = 0x8;
		constexpr std::ptrdiff_t ParticlePosition = 0x18;

		// CNewParticleEffect
		constexpr std::ptrdiff_t NewEffectRenderHandle = 0x18;
		constexpr std::ptrdiff_t NewEffectCollection = 0x20;
		constexpr std::ptrdiff_t NewEffectNext = 0x21c8;

		// CParticleCollection
		constexpr std::ptrdiff_t ActiveParticles = 0x3c;
		constexpr std::ptrdiff_t Definition = 0x60;
		constexpr std::ptrdiff_t ControlPoints = 0x80;
		constexpr std::ptrdiff_t ControlPointSize = 0x50;
		constexpr int MaxControlPoint = 63;
		/// m_Position, m_PrevPosition
		constexpr std::ptrdiff_t ControlPointPositions[2] = {0x0, 0xc};
		/// m_ControlPointHitBoxes: the previous boxes' count and pointer. Then a box's transform translation
		constexpr std::ptrdiff_t HitBoxes = 0x1480;
		constexpr std::ptrdiff_t HitBoxesSize = 0x20;
		constexpr std::ptrdiff_t PreviousBoxCount = 0xc;
		constexpr std::ptrdiff_t PreviousBoxes = 0x18;
		constexpr std::ptrdiff_t BoxSize = 0x48;
		constexpr std::ptrdiff_t BoxTranslation[3] = {0x24, 0x34, 0x44};
		constexpr std::ptrdiff_t ChildNext = 0x1c88;
		constexpr std::ptrdiff_t ChildrenHead = 0x1cc0;
		constexpr std::ptrdiff_t Center = 0x1cc8;
		constexpr std::ptrdiff_t BoundsValid = 0x1cd4;
		constexpr std::ptrdiff_t MinBounds = 0x1cd8;
		constexpr std::ptrdiff_t MaxBounds = 0x1ce4;
		constexpr std::ptrdiff_t HighestControlPoint = 0x1cf0;
		constexpr std::ptrdiff_t Attributes = 0x1d20;
		constexpr std::ptrdiff_t InitialAttributes = 0x1e20;
		constexpr std::ptrdiff_t Strides = 0x1f20;
		constexpr std::ptrdiff_t InitialStrides = 0x2020;
		/// XYZ, PREV_XYZ, TRACE_P0 and TRACE_P1. Positions only when the stride is a vec3's
		constexpr int PositionAttributes[] = {0, 2, 17, 18};
		constexpr std::size_t Vec3Stride = 12;
		/// The definition's flag RecomputeBounds skips bounds for. Taken as particles not in world space
		constexpr std::ptrdiff_t DefinitionScreenSpace = 0x229;

		// CViewRenderBeams and Beam_t
		constexpr std::ptrdiff_t ActiveBeams = 0x8;
		constexpr std::ptrdiff_t BeamNext = 0x40;
		constexpr std::ptrdiff_t BeamAttachments = 0x54;
		constexpr int BeamAttachmentCount = 10;
		constexpr std::ptrdiff_t BeamTrail = 0x388;
		/// BeamTrail_t: next, then its position
		constexpr std::ptrdiff_t TrailOrigin = 0x10;

		// engine.dll

		// S_AllocChannel's static channels from MAX_DYNAMIC_CHANNELS: mov eax, 64, then lea rcx, [channels[64].sfx] (0x180039830)
		constexpr const char* ChannelsPattern = "B8 40 00 00 00 3B D0 7E ?? 48 8D 0D ?? ?? ?? ?? 48 39 39";
		constexpr std::size_t FirstStaticChannel = 1;
		constexpr std::size_t ChannelsDisplacement = 12;
		// against MAX_CHANNELS, then mov [total_channels], edx (0x180039852)
		constexpr const char* TotalChannelsPattern =
			"81 FA 80 00 00 00 75 ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? E9 ?? ?? ?? ?? 3B C2 7D ?? 48 63 C8 EB ?? 48 8B CA FF C2 89 15";
		// snd_dumpclientsounds reading a channel's origin y and x (0x18003c061)
		constexpr const char* ChannelOriginPattern = "F3 42 0F 2C B4 2F EC 00 00 00 F3 42 0F 2C BC 2F E8 00 00 00";
		constexpr std::ptrdiff_t ChannelSize = 0x140;
		constexpr std::ptrdiff_t ChannelSfx = 0x8;
		constexpr std::ptrdiff_t ChannelOrigin = 0xe8;
		constexpr int MaxChannels = 128;
		// every add pushing on s_pOverlays (7 of them). CIVDebugOverlay::GetFirst returns s_pOverlayText
		constexpr const char* OverlayPushPattern = "48 8B 05 ?? ?? ?? ?? 48 89 43 10 8B 05 ?? ?? ?? ?? FF C8 48 89 1D";
		constexpr const char* GetFirstTextPattern = "48 8B 05 ?? ?? ?? ?? C3";
		constexpr int GetFirstTextSlot = 11;
		constexpr std::ptrdiff_t OverlayType = 0x0;
		constexpr std::ptrdiff_t OverlayNext = 0x10;
		constexpr std::ptrdiff_t TextUseOrigin = 0xc;
		constexpr std::ptrdiff_t TextNext = 0x238;

		using RenderableChangedFn = void (*)(void* leafSystem, unsigned short handle);

		struct ClientState
		{
			ModuleImage image;
			std::byte* particleMgr = nullptr;
			/// CParticleEffect::GetSortOrigin, and where it keeps the origin
			std::uintptr_t storedSortOrigin = 0;
			std::ptrdiff_t sortOrigin = 0;
			std::ptrdiff_t newEffectSortOrigin = 0;
			void** leafSystem = nullptr;
			int renderableChangedSlot = 0;
			std::uintptr_t beamsVTable = 0;
			/// The static CViewRenderBeams, found once it's constructed
			std::byte* beams = nullptr;
		};

		struct EngineState
		{
			std::byte* channels = nullptr;
			const int* totalChannels = nullptr;
			std::byte** overlays = nullptr;
			std::byte** overlayText = nullptr;
		};

		ClientState& Client()
		{
			static ClientState state;
			return state;
		}

		EngineState& Engine()
		{
			static EngineState state;
			return state;
		}

		template <class T>
		T& Field(void* object, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(static_cast<std::byte*>(object) + offset);
		}

		void ShiftFloat(float& value, double by)
		{
			value = mirror::Narrow(static_cast<double>(value) - by);
		}

		void Shift(void* object, std::ptrdiff_t offset, const math::Vector3d& delta)
		{
			auto& value = Field<math::Vector3f>(object, offset);
			value = mirror::Narrow(math::Vector3d(value) - delta);
		}

		std::expected<std::size_t, std::string> FindIn(std::span<const std::byte> code, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(signature.error());
			auto found = signature->FindUnique(code);
			if (!found)
				return std::unexpected(std::format("{}: {}", what, found.error()));
			return *found;
		}

		std::vector<std::size_t> FindEvery(std::span<const std::byte> code, const char* pattern)
		{
			auto signature = Signature::Parse(pattern);
			return signature ? signature->FindAll(code) : std::vector<std::size_t>{};
		}

		bool StartsWith(std::uintptr_t function, const char* pattern)
		{
			auto signature = Signature::Parse(pattern);
			return signature && signature->MatchesStartOf({reinterpret_cast<const std::byte*>(function), 0x40});
		}

		void RenderableChanged(unsigned short handle)
		{
			const auto& state = Client();
			if (handle == InvalidIndex || !state.leafSystem || !*state.leafSystem)
				return;
			void* leafSystem = *state.leafSystem;
			(*reinterpret_cast<RenderableChangedFn**>(leafSystem))[state.renderableChangedSlot](leafSystem, handle);
		}

		/// Its particles, or its local space, and its bounds. m_LastMin and m_LastMax stay, so the next update sees it
		/// moved and places it again
		void ShiftEffect(std::byte* binding, const math::Vector3d& delta)
		{
			const auto& state = Client();
			if (Field<bool>(binding, LocalTransformIdentity))
			{
				auto* elements = Field<std::byte*>(binding, MaterialsElements);
				for (auto i = Field<std::uint16_t>(binding, MaterialsHead); elements && i != InvalidIndex;
					 i = Field<std::uint16_t>(elements, i * ElementSize + ElementNext))
				{
					auto* sentinel = Field<std::byte*>(elements, i * ElementSize) + MaterialSentinel;
					for (auto* particle = Field<std::byte*>(sentinel, ParticleNext); particle && particle != sentinel;
						 particle = Field<std::byte*>(particle, ParticleNext))
						Shift(particle, ParticlePosition, delta);
				}
			}
			else
			{
				for (std::size_t axis = 0; axis < 3; ++axis)
					ShiftFloat(Field<float>(binding, LocalTransformTranslation[axis]), delta[axis]);
			}
			Shift(binding, BindingMin, delta);
			Shift(binding, BindingMax, delta);
			// an entity's sim gives its own origin, which the entity shift already moved
			auto* sim = Field<std::byte*>(binding, BindingSim);
			if (sim && (*reinterpret_cast<std::uintptr_t**>(sim))[GetSortOriginSlot] == state.storedSortOrigin)
				Shift(sim, state.sortOrigin, delta);
		}

		/// Blocks of four particles: the x of each, then the y, then the z. The stride is floats per block
		void ShiftAttribute(std::byte* collection, std::ptrdiff_t pointers, std::ptrdiff_t strides, int attribute, int count,
			const math::Vector3d& delta)
		{
			auto* data = Field<float*>(collection, pointers + attribute * 8);
			auto stride = Field<std::size_t>(collection, strides + attribute * 8);
			if (!data || stride != Vec3Stride)
				return;
			// initial values that are the live ones
			if (pointers == InitialAttributes && data == Field<float*>(collection, Attributes + attribute * 8))
				return;
			for (int block = 0; block < (count + 3) / 4; ++block)
			{
				auto* lanes = data + block * stride;
				for (int lane = 0; lane < 4; ++lane)
				{
					ShiftFloat(lanes[lane], delta.x);
					ShiftFloat(lanes[4 + lane], delta.y);
					ShiftFloat(lanes[8 + lane], delta.z);
				}
			}
		}

		/// false for a collection that isn't in world space
		bool ShiftCollection(std::byte* collection, const math::Vector3d& delta)
		{
			auto* definition = Field<std::byte*>(collection, Definition);
			if (definition && Field<bool>(definition, DefinitionScreenSpace))
				return false;
			int count = Field<int>(collection, ActiveParticles);
			for (int attribute : PositionAttributes)
			{
				ShiftAttribute(collection, Attributes, Strides, attribute, count, delta);
				ShiftAttribute(collection, InitialAttributes, InitialStrides, attribute, count, delta);
			}
			int highest = std::min(Field<int>(collection, HighestControlPoint), MaxControlPoint);
			for (int point = 0; point <= highest; ++point)
			{
				for (auto position : ControlPointPositions)
					Shift(collection, ControlPoints + point * ControlPointSize + position, delta);
				// last frame's boxes. Bone-locked particles move by the change from them
				auto* hitBoxes = collection + HitBoxes + point * HitBoxesSize;
				auto* boxes = Field<std::byte*>(hitBoxes, PreviousBoxes);
				for (int box = 0; boxes && box < Field<int>(hitBoxes, PreviousBoxCount); ++box)
				{
					for (std::size_t axis = 0; axis < 3; ++axis)
						ShiftFloat(Field<float>(boxes, box * BoxSize + BoxTranslation[axis]), delta[axis]);
				}
			}
			if (Field<bool>(collection, BoundsValid))
			{
				Shift(collection, MinBounds, delta);
				Shift(collection, MaxBounds, delta);
				Shift(collection, Center, delta);
			}
			for (auto* child = Field<std::byte*>(collection, ChildrenHead); child; child = Field<std::byte*>(child, ChildNext))
				ShiftCollection(child, delta);
			return true;
		}

		/// The static that starts with the vtable. Its constructor runs after the patches apply
		std::byte* FindBeams(const ModuleImage& image, std::uintptr_t vtable)
		{
			const auto* words = reinterpret_cast<const std::uintptr_t*>(image.image.data());
			const auto* end = words + image.image.size() / sizeof(std::uintptr_t);
			const auto* found = std::find(words, end, vtable);
			return found == end ? nullptr : reinterpret_cast<std::byte*>(const_cast<std::uintptr_t*>(found));
		}

		int ShiftBeams(const math::Vector3d& delta)
		{
			auto& state = Client();
			if (!state.beams)
			{
				state.beams = FindBeams(state.image, state.beamsVTable);
				if (state.beams)
					Log::Info("client frame: beams at +{:#x}", state.beams - state.image.image.data());
			}
			if (!state.beams)
				return 0;
			int shifted = 0;
			for (auto* beam = Field<std::byte*>(state.beams, ActiveBeams); beam; beam = Field<std::byte*>(beam, BeamNext))
			{
				for (int i = 0; i < BeamAttachmentCount; ++i)
					Shift(beam, BeamAttachments + i * 12, delta);
				for (auto* node = Field<std::byte*>(beam, BeamTrail); node; node = Field<std::byte*>(node, 0))
					Shift(node, TrailOrigin, delta);
				++shifted;
			}
			return shifted;
		}

		void ClientFrameMoved(const math::Vector3d& from, const math::Vector3d& to)
		{
			const auto& state = Client();
			auto delta = to - from;
			auto* manager = state.particleMgr;
			int effects = 0;
			auto* elements = Field<std::byte*>(manager, EffectsElements);
			for (auto i = Field<std::uint16_t>(manager, EffectsHead); elements && i != InvalidIndex;
				 i = Field<std::uint16_t>(elements, i * ElementSize + ElementNext))
			{
				if (auto* binding = Field<std::byte*>(elements, i * ElementSize))
				{
					ShiftEffect(binding, delta);
					++effects;
				}
			}
			int systems = 0;
			int skipped = 0;
			for (auto* effect = Field<std::byte*>(manager, NewEffectsHead); effect; effect = Field<std::byte*>(effect, NewEffectNext))
			{
				if (!ShiftCollection(effect + NewEffectCollection, delta))
				{
					++skipped;
					continue;
				}
				Shift(effect, state.newEffectSortOrigin, delta);
				// a sleeping effect doesn't see every control point moving as a move
				RenderableChanged(Field<unsigned short>(effect, NewEffectRenderHandle));
				++systems;
			}
			int beams = ShiftBeams(delta);
			Log::Info("client frame: {} particle effects, {} particle systems ({} not in world space) and {} beams shifted", effects,
				systems, skipped, beams);
		}

		void EngineFrameMoved(const math::Vector3d& from, const math::Vector3d& to)
		{
			const auto& state = Engine();
			auto delta = to - from;
			int sounds = 0;
			int total = std::min(*state.totalChannels, MaxChannels);
			for (int i = 0; i < total; ++i)
			{
				auto* channel = state.channels + i * ChannelSize;
				if (Field<void*>(channel, ChannelSfx))
				{
					Shift(channel, ChannelOrigin, delta);
					++sounds;
				}
			}
			// overlays are added on the main thread, same as this
			int overlays = 0;
			for (auto* overlay = *state.overlays; overlay; overlay = Field<std::byte*>(overlay, OverlayNext))
			{
				// box, sphere and box2 have one position, line and swept box two, triangle three
				switch (Field<int>(overlay, OverlayType))
				{
				case 3:
					Shift(overlay, 0x30, delta);
					[[fallthrough]];
				case 2:
				case 4:
					Shift(overlay, 0x24, delta);
					[[fallthrough]];
				case 0:
				case 1:
				case 5:
					Shift(overlay, 0x18, delta);
					++overlays;
					break;
				default:
					break;
				}
			}
			for (auto* text = *state.overlayText; text; text = Field<std::byte*>(text, TextNext))
			{
				if (Field<bool>(text, TextUseOrigin))
				{
					Shift(text, 0, delta);
					++overlays;
				}
			}
			Log::Info("client frame: {} sounds and {} overlays shifted", sounds, overlays);
		}
	}

	std::expected<void, std::string> ClientShiftPatch::Apply(const ModuleImage& image)
	{
		auto& state = Client();
		state.image = image;
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		for (auto [pattern, what] : ClientLayouts)
		{
			if (FindEvery(image.code, pattern).empty())
				return std::unexpected(std::format("{} doesn't look as expected", what));
		}

		auto ctor = FindIn(image.code, ParticleMgrCtorPattern, "CParticleMgr::CParticleMgr");
		if (!ctor)
			return std::unexpected(ctor.error());
		for (auto at : FindEvery(image.code, ParticleMgrStaticPattern))
		{
			auto target = CallTarget(code + at + ParticleMgrStaticCall);
			if (target && *target == code + *ctor)
				state.particleMgr = reinterpret_cast<std::byte*>(RelativeTarget(code + at + 3));
		}
		if (!state.particleMgr)
			return std::unexpected("no g_ParticleMgr");

		auto changed = FindIn(image.code, RenderableChangedPattern, "CNewParticleEffect::DetectChanges");
		if (!changed)
			return std::unexpected(changed.error());
		state.leafSystem = reinterpret_cast<void**>(RelativeTarget(code + *changed + 3));
		state.renderableChangedSlot = ReadAt<std::uint8_t>(code + *changed + RenderableChangedSlotByte) / 8;

		for (auto [name, offset] :
			{std::pair{"CParticleEffect", &state.sortOrigin}, std::pair{"CNewParticleEffect", &state.newEffectSortOrigin}})
		{
			auto vtable = platform::FindVTable(image, name);
			if (!vtable)
				return std::unexpected(vtable.error());
			auto getSortOrigin = (*vtable)[GetSortOriginSlot];
			if (!StartsWith(getSortOrigin, StoredSortOriginPattern))
				return std::unexpected(std::format("{}::GetSortOrigin doesn't look as expected", name));
			*offset = ReadAt<std::int32_t>(getSortOrigin + 3);
			if (offset == &state.sortOrigin)
				state.storedSortOrigin = getSortOrigin;
		}

		auto beams = platform::FindVTable(image, "CViewRenderBeams");
		if (!beams)
			return std::unexpected(beams.error());
		state.beamsVTable = reinterpret_cast<std::uintptr_t>(*beams);

		OnFrameMoved(&ClientFrameMoved);
		return {};
	}

	std::expected<void, std::string> EngineShiftPatch::Apply(const ModuleImage& image)
	{
		auto& state = Engine();
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		auto channels = FindIn(image.code, ChannelsPattern, "S_AllocChannel");
		if (!channels)
			return std::unexpected(channels.error());
		auto firstStatic = ReadAt<std::int32_t>(code + *channels + FirstStaticChannel);
		state.channels = reinterpret_cast<std::byte*>(RelativeTarget(code + *channels + ChannelsDisplacement) - ChannelSfx) -
			static_cast<std::ptrdiff_t>(firstStatic) * ChannelSize;
		auto total = FindIn(image.code, TotalChannelsPattern, "S_AllocChannel");
		if (!total)
			return std::unexpected(total.error());
		state.totalChannels =
			reinterpret_cast<const int*>(RelativeTarget(code + *total + Signature::Parse(TotalChannelsPattern)->Size()));
		if (FindEvery(image.code, ChannelOriginPattern).empty())
			return std::unexpected("channel_t doesn't look as expected");

		auto pushes = FindEvery(image.code, OverlayPushPattern);
		if (pushes.empty())
			return std::unexpected("no overlay push");
		state.overlays = reinterpret_cast<std::byte**>(RelativeTarget(code + pushes.front() + 3));
		for (auto at : pushes)
		{
			if (RelativeTarget(code + at + 3) != reinterpret_cast<std::uintptr_t>(state.overlays))
				return std::unexpected("overlays pushed on more than one list");
		}
		auto overlay = platform::FindVTable(image, "CIVDebugOverlay");
		if (!overlay)
			return std::unexpected(overlay.error());
		auto getFirst = (*overlay)[GetFirstTextSlot];
		if (!StartsWith(getFirst, GetFirstTextPattern))
			return std::unexpected("CIVDebugOverlay::GetFirst doesn't look as expected");
		state.overlayText = reinterpret_cast<std::byte**>(RelativeTarget(getFirst + 3));

		OnFrameMoved(&EngineFrameMoved);
		return {};
	}
}
