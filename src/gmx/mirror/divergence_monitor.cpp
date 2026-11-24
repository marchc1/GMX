#include "gmx/mirror/divergence_monitor.h"

#include "gmx/log.h"

#include <algorithm>

namespace gmx::mirror
{
	namespace
	{
		std::size_t Combine(std::size_t seed, std::size_t value)
		{
			return seed ^ (value + 0x9E3779B97F4A7C15ull + (seed << 6) + (seed >> 2));
		}

		struct Piece
		{
			std::uintptr_t address = 0;
			std::size_t length = 0;
		};

		/// Two aligned watchpoints covering a 12 byte vector exactly
		std::optional<std::array<Piece, 2>> PiecesOf(const math::Vector3f* mirror)
		{
			auto address = reinterpret_cast<std::uintptr_t>(mirror);
			if (address % 4 != 0)
				return std::nullopt;
			if (address % 8 == 0)
				return std::array{Piece{address, 8}, Piece{address + 8, 4}};
			return std::array{Piece{address, 4}, Piece{address + 4, 8}};
		}
	}

	std::size_t DivergenceKindHash::operator()(const DivergenceKind& kind) const
	{
		return Combine(std::hash<const void*>{}(kind.field), std::hash<std::string_view>{}(kind.ownerClass));
	}

	std::size_t WriterSiteHash::operator()(const WriterSite& site) const
	{
		auto seed = DivergenceKindHash{}({site.field, site.ownerClass});
		for (auto frame : site.frames)
			seed = Combine(seed, frame);
		return seed;
	}

	DivergenceMonitor::DivergenceMonitor(ShadowTable& table, std::optional<platform::WriteWatchpoints> watchpoints,
		Options options)
		: table_(table)
		, watchpoints_(std::move(watchpoints))
		, options_(std::move(options))
	{
		table_.OnDivergence([this](const Divergence& divergence) { OnDivergence(divergence); });
	}

	DivergenceMonitor::~DivergenceMonitor()
	{
		table_.OnDivergence(nullptr);
	}

	void DivergenceMonitor::EndFrame()
	{
		if (watchpoints_)
		{
			CollectHits();
			RetireWatches();
		}

		table_.Sweep();

		if (watchpoints_)
			ArmWatches();
		candidates_.clear();
	}

	void DivergenceMonitor::ForgetOwner(const void* owner)
	{
		for (int watch = 0; watch < Watches; ++watch)
		{
			if (watches_[watch] && watches_[watch]->target.owner == owner)
				Disarm(watch);
		}

		std::erase_if(candidates_, [owner](const Candidate& candidate) { return candidate.owner == owner; });
		classes_.erase(owner);
		table_.ForgetOwner(owner);
	}

	void DivergenceMonitor::OnDivergence(const Divergence& divergence)
	{
		DivergenceKind kind{.field = divergence.field, .ownerClass = ClassOfOwner(divergence.owner)};
		divergences_.Add(kind);

		if (watchpoints_ && candidates_.size() < MaxCandidates)
			candidates_.push_back({.mirror = divergence.mirror, .owner = divergence.owner, .kind = kind});
	}

	std::string_view DivergenceMonitor::ClassOfOwner(const void* owner)
	{
		if (!options_.classOf)
			return {};

		auto [known, added] = classes_.try_emplace(owner);
		if (added)
			known->second = options_.classOf(owner);
		return known->second;
	}

	void DivergenceMonitor::CollectHits()
	{
		// x, y and z stores from one call trap separately. Same watch and same callers is one write
		struct Call
		{
			int watch = 0;
			std::uintptr_t caller = 0;
			std::uintptr_t callersCaller = 0;

			bool operator==(const Call&) const = default;
		};
		std::vector<Call> calls;

		for (const auto& hit : watchpoints_->TakeHits())
		{
			int index = hit.slot / SlotsPerWatch;
			auto& watch = watches_[index];
			if (!watch || hit.depth == 0 || Ignored(hit.frames[0]))
				continue;

			Call call{index, hit.frames[1], hit.frames[2]};
			if (std::ranges::find(calls, call) != calls.end())
				continue;
			calls.push_back(call);

			WriterSite site{.field = watch->target.kind.field, .ownerClass = watch->target.kind.ownerClass};
			std::copy_n(hit.frames.begin(), std::min(site.frames.size(), hit.depth), site.frames.begin());
			bool isNew = writers_.Count(site) == 0;
			writers_.Add(site);
			watch->hit = true;
			if (isNew && options_.onNewWriter)
				options_.onNewWriter(site);
		}
	}

	void DivergenceMonitor::RetireWatches()
	{
		for (int watch = 0; watch < Watches; ++watch)
		{
			if (watches_[watch] && (watches_[watch]->hit || --watches_[watch]->framesLeft <= 0))
				Disarm(watch);
		}
	}

	void DivergenceMonitor::ArmWatches()
	{
		// least sampled kinds first, so rare writers get found next to common ones
		std::ranges::stable_sort(candidates_, {}, [this](const Candidate& candidate) { return samples_.Count(candidate.kind); });

		auto candidate = candidates_.begin();
		for (int watch = 0; watch < Watches && watchpoints_; ++watch)
		{
			if (watches_[watch])
				continue;

			auto watched = [this](const Candidate& c) {
				return std::ranges::any_of(watches_, [&](const auto& w) { return w && w->target.mirror == c.mirror; });
			};
			while (candidate != candidates_.end() && watched(*candidate))
				++candidate;
			if (candidate == candidates_.end())
				return;

			if (Arm(watch, *candidate))
				samples_.Add(candidate->kind);
			++candidate;
		}
	}

	bool DivergenceMonitor::Arm(int watch, const Candidate& candidate)
	{
		auto pieces = PiecesOf(candidate.mirror);
		if (!pieces)
			return false;

		for (int piece = 0; piece < SlotsPerWatch; ++piece)
		{
			auto [address, length] = (*pieces)[piece];
			auto armed = watchpoints_->Watch(watch * SlotsPerWatch + piece, reinterpret_cast<const void*>(address), length);
			if (!armed)
			{
				StopSampling(armed.error());
				return false;
			}
		}

		watches_[watch] = Watch{.target = candidate, .framesLeft = options_.watchFrames};
		return true;
	}

	void DivergenceMonitor::Disarm(int watch)
	{
		watches_[watch].reset();
		if (!watchpoints_)
			return;

		for (int piece = 0; piece < SlotsPerWatch; ++piece)
		{
			auto cleared = watchpoints_->Clear(watch * SlotsPerWatch + piece);
			if (!cleared)
			{
				StopSampling(cleared.error());
				return;
			}
		}
	}

	bool DivergenceMonitor::Ignored(std::uintptr_t address) const
	{
		auto begin = reinterpret_cast<std::uintptr_t>(options_.ignoredCode.data());
		return address >= begin && address < begin + options_.ignoredCode.size();
	}

	void DivergenceMonitor::StopSampling(std::string_view reason)
	{
		Log::Warning("mirror: no more write sampling: {}", reason);
		watches_.fill(std::nullopt);
		watchpoints_.reset();
	}
}
