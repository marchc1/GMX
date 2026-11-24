#pragma once

#include "gmx/mirror/shadow_table.h"
#include "gmx/mirror/tally.h"
#include "gmx/platform/watchpoints.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

// Counts every divergence a shadow table sees, and catches a sample of the code that wrote them
// by watching diverged floats with hardware watchpoints

namespace gmx::mirror
{
	struct DivergenceKind
	{
		const Field* field = nullptr;
		std::string_view ownerClass;

		bool operator==(const DivergenceKind&) const = default;
	};

	struct WriterSite
	{
		const Field* field = nullptr;
		std::string_view ownerClass;
		/// The writer, then its callers
		std::array<std::uintptr_t, 3> frames{};

		bool operator==(const WriterSite&) const = default;
	};

	struct DivergenceKindHash
	{
		std::size_t operator()(const DivergenceKind& kind) const;
	};

	struct WriterSiteHash
	{
		std::size_t operator()(const WriterSite& site) const;
	};

	class DivergenceMonitor
	{
	public:
		using ClassOf = std::function<std::string_view(const void* owner)>;
		using WriterHandler = std::function<void(const WriterSite& site)>;

		struct Options
		{
			ClassOf classOf;
			/// Writes from here don't count. GMX's own code goes here
			std::span<const std::byte> ignoredCode;
			/// How long a diverged float stays watched without a write
			int watchFrames = 4;
			/// Called the first time a writer is caught
			WriterHandler onNewWriter;
		};

		/// Without watchpoints it only counts
		DivergenceMonitor(ShadowTable& table, std::optional<platform::WriteWatchpoints> watchpoints, Options options);
		~DivergenceMonitor();
		DivergenceMonitor(const DivergenceMonitor&) = delete;
		DivergenceMonitor& operator=(const DivergenceMonitor&) = delete;

		/// Sweeps the table, takes the writes caught since last time and moves the watchpoints on
		void EndFrame();

		/// Drops the owner's shadows and stops watching it. Call before its memory goes away
		void ForgetOwner(const void* owner);

		const Tally<DivergenceKind, DivergenceKindHash>& Divergences() const { return divergences_; }
		const Tally<WriterSite, WriterSiteHash>& Writers() const { return writers_; }
		bool Sampling() const { return watchpoints_.has_value(); }

	private:
		static constexpr std::size_t MaxCandidates = 256;
		static constexpr int SlotsPerWatch = 2;
		static constexpr int Watches = platform::WriteWatchpoints::Slots / SlotsPerWatch;

		struct Candidate
		{
			math::Vector3f* mirror = nullptr;
			const void* owner = nullptr;
			DivergenceKind kind;
		};

		struct Watch
		{
			Candidate target;
			int framesLeft = 0;
			bool hit = false;
		};

		void OnDivergence(const Divergence& divergence);
		std::string_view ClassOfOwner(const void* owner);
		void CollectHits();
		void RetireWatches();
		void ArmWatches();
		bool Arm(int watch, const Candidate& candidate);
		void Disarm(int watch);
		bool Ignored(std::uintptr_t address) const;
		void StopSampling(std::string_view reason);

		ShadowTable& table_;
		std::optional<platform::WriteWatchpoints> watchpoints_;
		Options options_;

		Tally<DivergenceKind, DivergenceKindHash> divergences_;
		Tally<WriterSite, WriterSiteHash> writers_;
		Tally<DivergenceKind, DivergenceKindHash> samples_;

		std::unordered_map<const void*, std::string_view> classes_;
		std::vector<Candidate> candidates_;
		std::array<std::optional<Watch>, Watches> watches_;
	};
}
