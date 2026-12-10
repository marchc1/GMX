#include "gmx/server/movement_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/server/movement_sites.h"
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
		// The Lua CMoveData:GetOrigin binding: the NULL check's message, then PushVector(&move->m_vecAbsOrigin)
		constexpr std::string_view NullMoveMessage = "Tried to use a NULL CMoveData!";
		constexpr std::string_view GetOriginName = "GetOrigin";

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
			entities->NotePlayer(player);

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
		/// lea reg, [rip + target] within reach: rdx for MSVC's call, rsi for GCC's
		bool LoadsAddress(std::uintptr_t function, std::uintptr_t target, std::size_t reach)
		{
			for (std::size_t at = 0; at + 7 <= reach; ++at)
			{
				auto code = function + at;
				if ((ReadAt<std::uint8_t>(code) & 0xFB) == 0x48 && ReadAt<std::uint8_t>(code + 1) == 0x8D &&
					(ReadAt<std::uint8_t>(code + 2) & 0xC7) == 0x05 && RelativeTarget(code + 3) == target)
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

			auto methodFunction = sites::MethodFunction.Get();
			if (!methodFunction)
				return std::unexpected(methodFunction.error());
			auto messageReach = sites::NullMessageReach.Get();
			if (!messageReach)
				return std::unexpected(messageReach.error());
			auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
			auto words = reinterpret_cast<const std::uintptr_t*>(image.image.data());
			std::optional<std::ptrdiff_t> found;
			for (std::size_t i = 0; i + 3 < image.image.size() / sizeof(std::uintptr_t); ++i)
			{
				if (std::ranges::find(names, words[i]) == names.end())
					continue;
				auto function = words[i + *methodFunction / sizeof(std::uintptr_t)];
				if (function < code || function >= code + image.code.size() || !LoadsAddress(function, messages.front(), *messageReach))
					continue;
				std::span<const std::byte> body{reinterpret_cast<const std::byte*>(function), 0x80};
				auto push = sites::PushOrigin.ResolveIn(body);
				if (!push)
					continue;
				if (found)
					return std::unexpected("more than one CMoveData:GetOrigin");
				auto field = push->Capture<std::int32_t>("moveOrigin");
				if (!field)
					return std::unexpected(field.error());
				found = *field;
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
		auto processMovement = sites::ProcessMovement.Resolve(image);
		if (!processMovement)
			return std::unexpected(processMovement.error());

		auto origin = FindMoveOrigin(image);
		if (!origin)
			return std::unexpected(origin.error());

		auto playStepSound = sites::PlayStepSound.Resolve(image);
		if (!playStepSound)
			return std::unexpected(playStepSound.error());
		return MovementSites{.processMovement = processMovement->Address(), .moveOrigin = *origin, .playStepSound = playStepSound->Address()};
	}

	std::expected<void, std::string> MovementPatch::Apply(const ModuleImage& image)
	{
		auto found = MovementSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(found->processMovement), reinterpret_cast<void*>(&ProcessMovementHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto step = Detour::Create(reinterpret_cast<void*>(found->playStepSound), reinterpret_cast<void*>(&PlayStepSoundHook));
		if (!step)
			return std::unexpected(step.error());

		auto& state = Current();
		state.moveOrigin = found->moveOrigin;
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
