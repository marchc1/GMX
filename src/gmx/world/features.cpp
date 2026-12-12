#include "gmx/world/features.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

namespace gmx::world
{
	namespace
	{
		constexpr std::uint32_t Magic = 0x46584d47;
		constexpr std::uint32_t Version = 1;
		/// GMX's world edge (coordinate_enums_patch.cpp)
		constexpr double WorldLimit = 8589934592.0;
		/// A feature over more cells than this is checked by every query instead
		constexpr double MostCells = 65536.0;

		std::uint64_t CellKey(std::int64_t x, std::int64_t y)
		{
			return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) | static_cast<std::uint32_t>(y);
		}
	}

	std::expected<std::vector<Feature>, std::string> ParseFeatures(std::span<const std::uint8_t> bytes)
	{
		std::size_t at = 0;
		auto take = [&](auto& value) {
			if (at + sizeof(value) > bytes.size())
				return false;
			std::memcpy(&value, bytes.data() + at, sizeof(value));
			at += sizeof(value);
			return true;
		};
		std::uint32_t magic = 0, version = 0, count = 0;
		if (!take(magic) || magic != Magic)
			return std::unexpected("not a features file");
		if (!take(version) || version != Version)
			return std::unexpected(std::format("version {}, not {}", version, Version));
		if (!take(count))
			return std::unexpected("it ends in its header");
		std::vector<Feature> features;
		features.reserve(std::min<std::size_t>(count, bytes.size() / 10));
		for (std::uint32_t f = 0; f < count; ++f)
		{
			Feature feature;
			std::uint32_t points = 0;
			if (!take(feature.style) || !take(feature.flags) || !take(feature.size) || !take(points) ||
				at + static_cast<std::size_t>(points) * 16 > bytes.size())
				return std::unexpected(std::format("it ends in feature {}", f));
			feature.points.resize(points);
			for (auto& point : feature.points)
			{
				take(point.x);
				take(point.y);
				if (!(std::abs(point.x) <= WorldLimit && std::abs(point.y) <= WorldLimit))
					return std::unexpected(std::format("feature {} has a point past the world's edge", f));
			}
			if (points == 0)
				continue;
			feature.min = feature.max = feature.points.front();
			for (const auto& point : feature.points)
			{
				feature.min = {std::min(feature.min.x, point.x), std::min(feature.min.y, point.y), 0.0};
				feature.max = {std::max(feature.max.x, point.x), std::max(feature.max.y, point.y), 0.0};
			}
			features.push_back(std::move(feature));
		}
		if (at != bytes.size())
			return std::unexpected("it goes on past its features");
		return features;
	}

	FeatureGrid::FeatureGrid(std::vector<Feature> features, double cellSize, double margin)
		: features_(std::move(features)), cellSize_(cellSize), margin_(margin)
	{
		for (std::uint32_t i = 0; i < features_.size(); ++i)
		{
			const auto& f = features_[i];
			double across = std::floor((f.max.x + margin_) / cellSize_) - std::floor((f.min.x - margin_) / cellSize_) + 1.0;
			double up = std::floor((f.max.y + margin_) / cellSize_) - std::floor((f.min.y - margin_) / cellSize_) + 1.0;
			if (!(across * up <= MostCells))
			{
				wide_.push_back(i);
				continue;
			}
			for (auto x = static_cast<std::int64_t>(std::floor((f.min.x - margin_) / cellSize_));
				 x <= static_cast<std::int64_t>(std::floor((f.max.x + margin_) / cellSize_)); ++x)
			{
				for (auto y = static_cast<std::int64_t>(std::floor((f.min.y - margin_) / cellSize_));
					 y <= static_cast<std::int64_t>(std::floor((f.max.y + margin_) / cellSize_)); ++y)
				{
					if (cells_.empty())
					{
						lowX_ = highX_ = x;
						lowY_ = highY_ = y;
					}
					lowX_ = std::min(lowX_, x);
					highX_ = std::max(highX_, x);
					lowY_ = std::min(lowY_, y);
					highY_ = std::max(highY_, y);
					cells_.emplace_back(CellKey(x, y), i);
				}
			}
		}
		std::ranges::sort(cells_);
	}

	std::vector<const Feature*> FeatureGrid::Near(double minX, double minY, double maxX, double maxY) const
	{
		std::vector<std::uint32_t> found = wide_;
		auto fromX = std::max(static_cast<std::int64_t>(std::floor(minX / cellSize_)), lowX_);
		auto toX = std::min(static_cast<std::int64_t>(std::floor(maxX / cellSize_)), highX_);
		auto fromY = std::max(static_cast<std::int64_t>(std::floor(minY / cellSize_)), lowY_);
		auto toY = std::min(static_cast<std::int64_t>(std::floor(maxY / cellSize_)), highY_);
		bool byCell = fromX <= toX && fromY <= toY;
		if (byCell && (toX - fromX + 1) * (toY - fromY + 1) > static_cast<std::int64_t>(cells_.size()))
		{
			// a region bigger than the cells there are: each feature checked once below
			found.resize(features_.size());
			for (std::uint32_t i = 0; i < found.size(); ++i)
				found[i] = i;
		}
		else if (byCell)
		{
			for (auto x = fromX; x <= toX; ++x)
			{
				for (auto y = fromY; y <= toY; ++y)
				{
					auto key = CellKey(x, y);
					for (auto it = std::ranges::lower_bound(cells_, std::pair{key, 0u}); it != cells_.end() && it->first == key; ++it)
						found.push_back(it->second);
				}
			}
		}
		std::ranges::sort(found);
		found.erase(std::unique(found.begin(), found.end()), found.end());
		std::vector<const Feature*> out;
		for (auto i : found)
		{
			const auto& f = features_[i];
			if (f.max.x + margin_ >= minX && f.min.x - margin_ <= maxX && f.max.y + margin_ >= minY && f.min.y - margin_ <= maxY)
				out.push_back(&f);
		}
		return out;
	}

	bool FeatureGrid::Any(double minX, double minY, double maxX, double maxY) const
	{
		auto touches = [&](const Feature& f) {
			return f.max.x + margin_ >= minX && f.min.x - margin_ <= maxX && f.max.y + margin_ >= minY && f.min.y - margin_ <= maxY;
		};
		if (std::ranges::any_of(wide_, [&](std::uint32_t i) { return touches(features_[i]); }))
			return true;
		auto fromX = std::max(static_cast<std::int64_t>(std::floor(minX / cellSize_)), lowX_);
		auto toX = std::min(static_cast<std::int64_t>(std::floor(maxX / cellSize_)), highX_);
		auto fromY = std::max(static_cast<std::int64_t>(std::floor(minY / cellSize_)), lowY_);
		auto toY = std::min(static_cast<std::int64_t>(std::floor(maxY / cellSize_)), highY_);
		if (fromX > toX || fromY > toY)
			return false;
		if ((toX - fromX + 1) * (toY - fromY + 1) > static_cast<std::int64_t>(cells_.size()))
			return std::ranges::any_of(features_, touches);
		for (auto x = fromX; x <= toX; ++x)
		{
			for (auto y = fromY; y <= toY; ++y)
			{
				auto key = CellKey(x, y);
				for (auto it = std::ranges::lower_bound(cells_, std::pair{key, 0u}); it != cells_.end() && it->first == key; ++it)
				{
					if (touches(features_[it->second]))
						return true;
				}
			}
		}
		return false;
	}
}
