#include "gmx/server/movement_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/constraint_frames.h"

#include <algorithm>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gmx::server
{
	namespace
	{
		// IGameMovement: the destructor, then ProcessMovement(player, move)
		constexpr int ProcessMovementSlot = 1;
		constexpr const char* ProcessMovementPattern =
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 49 8B D8 0F 29 74 24 40 48 8B FA 48 8B F1";

		// The Lua CMoveData:GetOrigin binding: the NULL check's message, then PushVector(&move->m_vecAbsOrigin)
		constexpr std::string_view NullMoveMessage = "Tried to use a NULL CMoveData!";
		constexpr std::string_view GetOriginName = "GetOrigin";
		// lua method entries: name, then the function 16 bytes on
		constexpr std::ptrdiff_t MethodFunction = 16;
		constexpr const char* PushOriginPattern = "48 8B 01 FF 90 F0 02 00 00 33 C0 48 83 C4 28 C3 48 8D 88 ?? ?? ?? ?? E8";
		constexpr std::size_t PushOriginField = 19;

		// CBasePlayer::PlayStepSound(origin, surface, volume, force) on CGMOD_Player (server.dll 0x1803012E0 in 2026.12.03).
		// CGameMovement passes it &mv->m_vecAbsOrigin
		constexpr int PlayStepSoundSlot = 0xD40 / 8;
		constexpr const char* PlayStepSoundPattern =
			"48 89 5C 24 20 55 56 57 48 8D AC 24 70 FF FF FF 48 81 EC 90 01 00 00 48 8B 05 ?? ?? ?? ?? 49 8B F8 "
			"0F 29 B4 24 80 01 00 00 48 8B F2 0F 28 F3 48 8B D9 83 78 1C 01";

		using ProcessMovementFn = void (*)(void* self, std::byte* player, std::byte* move);
		using PlayStepSoundFn = void (*)(std::byte* player, math::Vector3f* origin, void* surface, float volume, bool force);

		struct Known
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		struct State
		{
			std::ptrdiff_t moveOrigin = 0;
			std::optional<Detour> detour;
			ProcessMovementFn original = nullptr;
			std::optional<Detour> stepDetour;
			PlayStepSoundFn originalStep = nullptr;
			std::mutex mutex;
			std::unordered_map<const void*, Known> origins;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		struct Frame
		{
			const void* move = nullptr;
			math::Vector3d origin;
		};
		thread_local std::optional<Frame> frame;

		math::Vector3f* OriginOf(std::byte* move)
		{
			return reinterpret_cast<math::Vector3f*>(move + Current().moveOrigin);
		}

		/// The move's origin in double before it runs: what Lua set it to, or the player's own, or the float
		math::Vector3d StartingOrigin(Entities& entities, std::byte* player, std::byte* move)
		{
			if (auto known = MoveOrigin(move))
				return *known;
			auto floats = *OriginOf(move);
			if (mirror::SameBits(floats, *entities.AbsOrigin(player)))
				return entities.Origin(player);
			return math::Vector3d(floats);
		}

		void ProcessMovementHook(void* self, std::byte* player, std::byte* move)
		{
			auto& state = Current();
			auto entities = TrackedEntities();
			if (!entities || !player || !move || frame)
				return state.original(self, player, move);

			auto origin = StartingOrigin(*entities, player, move);
			if (!vphysics::IsFar(origin))
				return state.original(self, player, move);

			*OriginOf(move) = {};
			frame = Frame{move, origin};
			{
				engine::QueryFrame queries(origin);
				state.original(self, player, move);
			}
			frame.reset();

			auto moved = origin + math::Vector3d(*OriginOf(move));
			*OriginOf(move) = mirror::Narrow(moved);
			SetMoveOrigin(move, moved);
			// FinishMove sets the player's origin from the move's float
			entities->ExpectOrigin(player, moved);
		}

		/// A footstep in a far move: the sound, who hears it and Lua's PlayerFootstep get the world position
		void PlayStepSoundHook(std::byte* player, math::Vector3f* origin, void* surface, float volume, bool force)
		{
			auto& state = Current();
			if (!frame || !origin)
				return state.originalStep(player, origin, surface, volume, force);
			auto world = mirror::Narrow(frame->origin + math::Vector3d(*origin));
			engine::AbsoluteQueries absolute;
			state.originalStep(player, &world, surface, volume, force);
		}

		/// Where a whole NUL-terminated string sits in the image
		std::vector<std::uintptr_t> FindStrings(const ModuleImage& image, std::string_view text)
		{
			std::string_view haystack(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			std::string terminated(1, '\0');
			terminated.append(text).push_back('\0');
			std::vector<std::uintptr_t> found;
			for (auto at = haystack.find(terminated); at != std::string_view::npos; at = haystack.find(terminated, at + 1))
				found.push_back(image.base + at + 1);
			return found;
		}

		/// lea rdx, [rip + target] somewhere in the first bytes
		bool LoadsAddress(std::uintptr_t function, std::uintptr_t target, std::size_t reach)
		{
			for (std::size_t at = 0; at + 7 <= reach; ++at)
			{
				auto code = function + at;
				if (ReadAt<std::uint8_t>(code) == 0x48 && ReadAt<std::uint8_t>(code + 1) == 0x8D && ReadAt<std::uint8_t>(code + 2) == 0x15 &&
					RelativeTarget(code + 3) == target)
					return true;
			}
			return false;
		}

		std::expected<std::ptrdiff_t, std::string> FindMoveOrigin(const ModuleImage& image)
		{
			auto messages = FindStrings(image, NullMoveMessage);
			auto names = FindStrings(image, GetOriginName);
			if (messages.size() != 1 || names.empty())
				return std::unexpected("CMoveData:GetOrigin's strings aren't there");

			auto push = Signature::Parse(PushOriginPattern);
			auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
			auto words = reinterpret_cast<const std::uintptr_t*>(image.image.data());
			std::optional<std::ptrdiff_t> found;
			for (std::size_t i = 0; i + 3 < image.image.size() / sizeof(std::uintptr_t); ++i)
			{
				if (std::ranges::find(names, words[i]) == names.end())
					continue;
				auto function = words[i + MethodFunction / sizeof(std::uintptr_t)];
				if (function < code || function >= code + image.code.size() || !LoadsAddress(function, messages.front(), 0x60))
					continue;
				std::span<const std::byte> body{reinterpret_cast<const std::byte*>(function), 0x80};
				auto at = push->FindUnique(body);
				if (!at)
					continue;
				if (found)
					return std::unexpected("more than one CMoveData:GetOrigin");
				found = ReadAt<std::int32_t>(function + *at + PushOriginField);
			}
			if (!found)
				return std::unexpected("no CMoveData:GetOrigin");
			return *found;
		}
	}

	std::optional<math::Vector3d> MoveFrame(const void* move)
	{
		if (frame && frame->move == move)
			return frame->origin;
		return std::nullopt;
	}

	std::optional<math::Vector3d> MoveOrigin(const void* move)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		auto known = state.origins.find(move);
		if (known == state.origins.end())
			return std::nullopt;
		auto floats = *OriginOf(static_cast<std::byte*>(const_cast<void*>(move)));
		if (!mirror::SameBits(floats, known->second.floats))
		{
			state.origins.erase(known);
			return std::nullopt;
		}
		return known->second.value;
	}

	void SetMoveOrigin(const void* move, const math::Vector3d& origin)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.origins[move] = {mirror::Narrow(origin), origin};
	}

	std::expected<MovementSites, std::string> MovementSites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CGameMovement");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto function = (*vtable)[ProcessMovementSlot];
		auto signature = Signature::Parse(ProcessMovementPattern);
		if (!signature || !signature->MatchesStartOf({reinterpret_cast<const std::byte*>(function), 0x100}))
			return std::unexpected("CGameMovement::ProcessMovement doesn't look as expected");

		auto origin = FindMoveOrigin(image);
		if (!origin)
			return std::unexpected(origin.error());

		auto player = platform::FindVTable(image, "CGMOD_Player");
		if (!player)
			return std::unexpected(player.error());
		auto playStepSound = (*player)[PlayStepSoundSlot];
		auto stepPattern = Signature::Parse(PlayStepSoundPattern);
		if (!stepPattern || !stepPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(playStepSound), 0x40}))
			return std::unexpected("CBasePlayer::PlayStepSound doesn't look as expected");
		return MovementSites{.processMovement = function, .moveOrigin = *origin, .playStepSound = playStepSound};
	}

	std::expected<void, std::string> MovementPatch::Apply(const ModuleImage& image)
	{
		auto sites = MovementSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->processMovement), reinterpret_cast<void*>(&ProcessMovementHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto step = Detour::Create(reinterpret_cast<void*>(sites->playStepSound), reinterpret_cast<void*>(&PlayStepSoundHook));
		if (!step)
			return std::unexpected(step.error());

		auto& state = Current();
		state.moveOrigin = sites->moveOrigin;
		state.original = detour->Original<ProcessMovementFn>();
		state.originalStep = step->Original<PlayStepSoundFn>();
		if (auto enabled = step->Enable(); !enabled)
			return enabled;
		state.stepDetour.emplace(std::move(*step));
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
