#include "gmx/vphysics/sleep_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/math/vector.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <array>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace gmx::vphysics
{
	namespace
	{
		// IVP_Core::calc_movement_state's verdict (sub_180077220 in 2026.09.17), through its first reference reads
		constexpr const char* VerdictPattern =
			"48 83 EC 18 F3 0F 10 81 30 02 00 00 66 48 0F 6E EA F2 0F 10 99 50 01 00 00 F2 0F 10 91 58 01 00 00 "
			"F2 0F 10 89 60 01 00 00 F2 0F 10 25 ?? ?? ?? ?? 0F 5A C0 0F 29 34 24 F2 0F 5C D8 F3 0F 10 81 34 02 00 00";

		// IVP_Core
		constexpr std::ptrdiff_t CoreRadius = 0x4;
		constexpr std::ptrdiff_t CoreEnvironment = 0x10;
		constexpr std::ptrdiff_t CoreRotSpeed = 0x130;
		constexpr std::ptrdiff_t CorePosition = 0x150;
		constexpr std::ptrdiff_t CoreRotationLastPsi = 0x180;
		constexpr std::ptrdiff_t CoreRotationNextPsi = 0x1A0;
		constexpr std::ptrdiff_t CoreShortTermTime = 0x200;
		constexpr std::ptrdiff_t CoreLongTermTime = 0x208;
		constexpr std::ptrdiff_t CoreShortTermRotation = 0x210;
		constexpr std::ptrdiff_t CoreLongTermRotation = 0x220;
		constexpr std::ptrdiff_t CoreShortTermPosition = 0x230;
		constexpr std::ptrdiff_t CoreLongTermPosition = 0x240;

		// IVP_Environment: the minimum calm interval
		constexpr std::ptrdiff_t EnvironmentCalmInterval = 0xC8;

		// what the verdict returns
		constexpr int Moving = 1;
		constexpr int Slow = 2;
		constexpr int Calm = 3;

		// IVP's thresholds, as the float constants it compares against
		constexpr double ShortTermDistanceSqr = 0.0001f;
		constexpr double ShortTermRotation = 0.000025f;
		constexpr double LongTermDistanceSqr = 0.01f;
		constexpr double LongTermRotation = 0.04f;
		constexpr float ForcedCalmSeconds = 4.0f;
		constexpr double MaxCalmRotation = 2.356194490192345;

		constexpr double ForgetAfterSeconds = 60.0;
		constexpr int PruneEvery = 4096;

		struct IvpTime
		{
			double seconds;
		};

		using VerdictFn = int (*)(void* core, IvpTime now);

		/// The two position references in double, and what IVP's float copies looked like when we last wrote them
		struct References
		{
			std::array<math::Vector3d, 2> positions;
			std::array<math::Vector3f, 2> floats;
			double lastUsed = 0.0;
		};

		struct State
		{
			std::optional<Detour> detour;
			VerdictFn original = nullptr;
			std::mutex mutex;
			std::unordered_map<const void*, References> references;
			int calls = 0;
		};

		std::optional<State>& Installed()
		{
			static std::optional<State> state;
			return state;
		}

		std::uintptr_t Address(const void* base, std::ptrdiff_t offset)
		{
			return reinterpret_cast<std::uintptr_t>(base) + offset;
		}

		template <class T>
		T Read(const void* core, std::ptrdiff_t offset)
		{
			return ReadAt<T>(Address(core, offset));
		}

		template <class T>
		void Write(void* core, std::ptrdiff_t offset, const T& value)
		{
			std::memcpy(reinterpret_cast<void*>(Address(core, offset)), &value, sizeof(T));
		}

		/// IVP's rotation difference: 2 (1 - (qa.qb)^2) r^2 with qa stored float
		double RotationDifference(const std::array<float, 4>& reference, const std::array<double, 4>& now, double radius)
		{
			double dot = reference[0] * now[0] + reference[1] * now[1] + reference[2] * now[2] + reference[3] * now[3];
			return (1.0 - dot * dot) * 2.0 * radius * radius;
		}

		std::array<float, 4> ToFloat(const std::array<double, 4>& q)
		{
			return {static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]), static_cast<float>(q[3])};
		}

		References& ReferencesFor(State& state, void* core, double now)
		{
			std::array<math::Vector3f, 2> floats = {Read<math::Vector3f>(core, CoreShortTermPosition), Read<math::Vector3f>(core, CoreLongTermPosition)};

			auto [entry, added] = state.references.try_emplace(core);
			References& references = entry->second;
			if (added || references.floats != floats)
			{
				// new to us, or someone else moved IVP's references: start from what IVP has
				references.positions = {math::Vector3d(floats[0]), math::Vector3d(floats[1])};
				references.floats = floats;
			}
			references.lastUsed = now;
			return references;
		}

		void SetReference(void* core, References& references, int which, std::ptrdiff_t positionOffset, const math::Vector3d& position)
		{
			references.positions[which] = position;
			references.floats[which] = position.ToFloat();
			Write(core, positionOffset, references.floats[which]);
		}

		void Prune(State& state, double now)
		{
			if (++state.calls % PruneEvery != 0)
				return;
			std::erase_if(state.references, [&](const auto& entry) { return now - entry.second.lastUsed > ForgetAfterSeconds; });
		}

		/// sub_180077220 with the position references in double
		int FarVerdict(State& state, void* core, IvpTime now)
		{
			References& references = ReferencesFor(state, core, now.seconds);
			Prune(state, now.seconds);

			double radius = Read<float>(core, CoreRadius);
			auto position = Read<math::Vector3d>(core, CorePosition);
			auto rotationNow = Read<std::array<double, 4>>(core, CoreRotationNextPsi);
			auto rotationLastPsi = Read<std::array<double, 4>>(core, CoreRotationLastPsi);

			if (math::LengthSqr(position - references.positions[0]) <= ShortTermDistanceSqr &&
				RotationDifference(Read<std::array<float, 4>>(core, CoreShortTermRotation), rotationNow, radius) <= ShortTermRotation)
			{
				float interval = Read<float>(Read<void*>(core, CoreEnvironment), EnvironmentCalmInterval);
				auto elapsed = static_cast<float>(now.seconds - Read<double>(core, CoreShortTermTime));
				if (elapsed <= interval)
					return Slow;

				auto maxSpin = static_cast<float>(MaxCalmRotation / interval);
				auto spin = Read<math::Vector3f>(core, CoreRotSpeed);
				if (spin.x * spin.x + spin.y * spin.y + spin.z * spin.z <= maxSpin * maxSpin)
					return Calm;
				if (RotationDifference(ToFloat(rotationLastPsi), rotationNow, radius) <= ShortTermRotation)
					return Calm;
			}

			Write(core, CoreShortTermRotation, ToFloat(rotationNow));
			SetReference(core, references, 0, CoreShortTermPosition, position);
			Write(core, CoreShortTermTime, now.seconds);

			if (math::LengthSqr(position - references.positions[1]) > LongTermDistanceSqr ||
				RotationDifference(Read<std::array<float, 4>>(core, CoreLongTermRotation), rotationLastPsi, radius) > LongTermRotation)
			{
				Write(core, CoreLongTermRotation, ToFloat(rotationLastPsi));
				SetReference(core, references, 1, CoreLongTermPosition, position);
				Write(core, CoreLongTermTime, now.seconds);
			}
			else if (static_cast<float>(now.seconds - Read<double>(core, CoreLongTermTime)) > ForcedCalmSeconds)
			{
				return Calm;
			}

			return Moving;
		}

		int VerdictHook(void* core, IvpTime now)
		{
			State& state = *Installed();
			if (math::Length(Read<math::Vector3d>(core, CorePosition)) < FarSleepDistance)
				return state.original(core, now);

			std::scoped_lock lock(state.mutex);
			return FarVerdict(state, core, now);
		}
	}

	std::expected<SleepPatchSites, std::string> SleepPatchSites::Locate(const ModuleImage& image)
	{
		auto signature = Signature::Parse(VerdictPattern);
		if (!signature)
			return std::unexpected(std::format("IVP sleep verdict: {}", signature.error()));
		auto offset = signature->FindUnique(image.code);
		if (!offset)
			return std::unexpected(std::format("IVP sleep verdict: {}", offset.error()));
		return SleepPatchSites{.verdict = reinterpret_cast<std::uintptr_t>(image.code.data()) + *offset};
	}

	std::expected<void, std::string> SleepPrecisionPatch::Apply(const ModuleImage& image)
	{
		auto sites = SleepPatchSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->verdict), reinterpret_cast<void*>(&VerdictHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Installed();
		state.emplace();
		state->detour.emplace(std::move(*detour));
		state->original = state->detour->Original<VerdictFn>();

		if (auto enabled = state->detour->Enable(); !enabled)
		{
			state.reset();
			return std::unexpected(enabled.error());
		}
		return {};
	}
}
