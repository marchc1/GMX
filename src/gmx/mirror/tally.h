#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gmx::mirror
{
	template <class Key, class Hash = std::hash<Key>>
	class Tally
	{
	public:
		void Add(const Key& key, std::size_t count = 1)
		{
			counts_[key] += count;
			total_ += count;
		}

		std::size_t Count(const Key& key) const
		{
			auto found = counts_.find(key);
			return found == counts_.end() ? 0 : found->second;
		}

		std::size_t Total() const { return total_; }
		std::size_t Distinct() const { return counts_.size(); }

		/// Most frequent first
		std::vector<std::pair<Key, std::size_t>> Ranked(std::size_t limit) const
		{
			std::vector<std::pair<Key, std::size_t>> ranked(counts_.begin(), counts_.end());
			auto count = std::min(limit, ranked.size());
			std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(),
				[](const auto& a, const auto& b) { return a.second > b.second; });
			ranked.resize(count);
			return ranked;
		}

	private:
		std::unordered_map<Key, std::size_t, Hash> counts_;
		std::size_t total_ = 0;
	};
}
