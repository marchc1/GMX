#include "gmx/vphysics/sleep_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/math/vector.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/ivp_sites.h"
#include "gmx/vphysics/sleep_sites.h"

#include <array>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>

namespace gmx::vphysics
{
	namespace
	{
		/// The IVP_Core and IVP_Environment fields the verdict reads, from sites::
		struct Layout
		{
			std::ptrdiff_t radius = 0;
			std::ptrdiff_t environment = 0;
			std::ptrdiff_t rotationSpeed = 0;
			std::ptrdiff_t position = 0;
			std::ptrdiff_t rotationLastPsi = 0;
			std::ptrdiff_t rotationNextPsi = 0;
			std::ptrdiff_t shortTermTime = 0;
			std::ptrdiff_t longTermTime = 0;
			std::ptrdiff_t shortTermRotation = 0;
			std::ptrdiff_t longTermRotation = 0;
			std::ptrdiff_t shortTermPosition = 0;
			std::ptrdiff_t longTermPosition = 0;
			std::ptrdiff_t calmInterval = 0;
		};

		std::expected<Layout, std::string> LoadLayout()
		{
			std::optional<std::string> error;
			auto get = [&](const auto& value) {
				auto got = value.Get();
				if (!got && !error)
					error = got.error();
				return got ? *got : std::remove_cvref_t<decltype(*got)>{};
			};
			Layout layout{
				.radius = get(sites::IvpCoreRadius),
				.environment = get(sites::IvpCoreEnvironment),
				.rotationSpeed = get(sites::IvpCoreRotationSpeed),
				.position = get(sites::IvpCorePosition),
				.rotationLastPsi = get(sites::IvpCoreRotationLastPsi),
				.rotationNextPsi = get(sites::IvpCoreRotationNextPsi),
				.shortTermTime = get(sites::IvpCoreShortTermTime),
				.longTermTime = get(sites::IvpCoreLongTermTime),
				.shortTermRotation = get(sites::IvpCoreShortTermRotation),
				.longTermRotation = get(sites::IvpCoreLongTermRotation),
				.shortTermPosition = get(sites::IvpCoreShortTermPosition),
				.longTermPosition = get(sites::IvpCoreLongTermPosition),
				.calmInterval = get(sites::IvpEnvironmentCalmInterval),
			};
			if (error)
				return std::unexpected(*error);
			return layout;
		}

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
			Layout layout;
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
			const auto& layout = state.layout;
			std::array<math::Vector3f, 2> floats = {Read<math::Vector3f>(core, layout.shortTermPosition), Read<math::Vector3f>(core, layout.longTermPosition)};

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
			const auto& layout = state.layout;
			References& references = ReferencesFor(state, core, now.seconds);
			Prune(state, now.seconds);

			double radius = Read<float>(core, layout.radius);
			auto position = Read<math::Vector3d>(core, layout.position);
			auto rotationNow = Read<std::array<double, 4>>(core, layout.rotationNextPsi);
			auto rotationLastPsi = Read<std::array<double, 4>>(core, layout.rotationLastPsi);

			if (math::LengthSqr(position - references.positions[0]) <= ShortTermDistanceSqr &&
				RotationDifference(Read<std::array<float, 4>>(core, layout.shortTermRotation), rotationNow, radius) <= ShortTermRotation)
			{
				float interval = Read<float>(Read<void*>(core, layout.environment), layout.calmInterval);
				auto elapsed = static_cast<float>(now.seconds - Read<double>(core, layout.shortTermTime));
				if (elapsed <= interval)
					return Slow;

				auto maxSpin = static_cast<float>(MaxCalmRotation / interval);
				auto spin = Read<math::Vector3f>(core, layout.rotationSpeed);
				if (spin.x * spin.x + spin.y * spin.y + spin.z * spin.z <= maxSpin * maxSpin)
					return Calm;
				if (RotationDifference(ToFloat(rotationLastPsi), rotationNow, radius) <= ShortTermRotation)
					return Calm;
			}

			Write(core, layout.shortTermRotation, ToFloat(rotationNow));
			SetReference(core, references, 0, layout.shortTermPosition, position);
			Write(core, layout.shortTermTime, now.seconds);

			if (math::LengthSqr(position - references.positions[1]) > LongTermDistanceSqr ||
				RotationDifference(Read<std::array<float, 4>>(core, layout.longTermRotation), rotationLastPsi, radius) > LongTermRotation)
			{
				Write(core, layout.longTermRotation, ToFloat(rotationLastPsi));
				SetReference(core, references, 1, layout.longTermPosition, position);
				Write(core, layout.longTermTime, now.seconds);
			}
			else if (static_cast<float>(now.seconds - Read<double>(core, layout.longTermTime)) > ForcedCalmSeconds)
			{
				return Calm;
			}

			return Moving;
		}

		int VerdictHook(void* core, IvpTime now)
		{
			State& state = *Installed();
			if (math::Length(Read<math::Vector3d>(core, state.layout.position)) < FarSleepDistance)
				return state.original(core, now);

			std::scoped_lock lock(state.mutex);
			return FarVerdict(state, core, now);
		}
	}

	std::expected<SleepPatchSites, std::string> SleepPatchSites::Locate(const ModuleImage& image)
	{
		auto verdict = sites::SleepVerdict.Resolve(image);
		if (!verdict)
			return std::unexpected(verdict.error());
		return SleepPatchSites{.verdict = verdict->Address()};
	}

	std::expected<void, std::string> SleepPrecisionPatch::Apply(const ModuleImage& image)
	{
		auto found = SleepPatchSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto layout = LoadLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(found->verdict), reinterpret_cast<void*>(&VerdictHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Installed();
		state.emplace();
		state->detour.emplace(std::move(*detour));
		state->original = state->detour->Original<VerdictFn>();
		state->layout = *layout;

		if (auto enabled = state->detour->Enable(); !enabled)
		{
			state.reset();
			return std::unexpected(enabled.error());
		}
		return {};
	}
}
