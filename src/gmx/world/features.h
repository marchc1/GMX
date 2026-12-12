#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/generator_registry.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A features file, lines and outlines in world x and y for generators to make things along or on: "GMXF", version 1,
// the feature count (uint32), then each feature: its style (uint8, an index into its layer's materials), flags (uint8),
// a size (float: a line's width, an outline's height), the point count (uint32), then the points (two doubles each).
// An outline doesn't repeat its first point. Little endian. A point past GMX's world edge, 2^33 out, makes it unreadable

namespace gmx::world
{
	struct Feature
	{
		/// FeatureBridge: a line that crosses over, in a straight line between its ends' ground
		static constexpr std::uint8_t Bridge = 0x1;

		std::uint8_t style = 0;
		std::uint8_t flags = 0;
		float size = 0.0f;
		std::vector<math::Vector3d> points;
		/// Of the points, z unused
		math::Vector3d min;
		math::Vector3d max;
	};

	std::expected<std::vector<Feature>, std::string> ParseFeatures(std::span<const std::uint8_t> bytes);

	/// The features file a layer's settings name ("file", in the map's pakfile), for a layer that also reads the ground
	std::expected<std::vector<Feature>, std::string> FeaturesFrom(const KeyValues& settings, const GeneratorContext& context);

	/// "a;b;c" without the blanks
	std::vector<std::string> SplitList(std::string_view text);

	/// Features by the square cells of cellSize their bounds touch, to find those near a chunk
	class FeatureGrid
	{
	public:
		FeatureGrid(std::vector<Feature> features, double cellSize, double margin);

		/// Each feature whose bounds, grown by the margin, touch x and y's range, once
		std::vector<const Feature*> Near(double minX, double minY, double maxX, double maxY) const;

		/// Whether Near would find any
		bool Any(double minX, double minY, double maxX, double maxY) const;

		const std::vector<Feature>& All() const { return features_; }

	private:
		std::vector<Feature> features_;
		double cellSize_;
		double margin_;
		std::vector<std::pair<std::uint64_t, std::uint32_t>> cells_;
		/// Features too big to file by cell
		std::vector<std::uint32_t> wide_;
		/// The cells any feature touches lie within these
		std::int64_t lowX_ = 0;
		std::int64_t lowY_ = -1;
		std::int64_t highX_ = 0;
		std::int64_t highY_ = -2;
	};
}
