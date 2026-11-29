#pragma once

#include "gmx/world/generator_registry.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <span>
#include <vector>

namespace gmx::world
{
	/// The world model's bounds from the start of a stock BSP: its header and first model
	std::expected<partition::Bounds, std::string> StockMapBounds(std::span<const std::uint8_t> header,
		std::span<const std::uint8_t> firstModel);

	/// Reads only what StockMapBounds needs
	std::expected<partition::Bounds, std::string> StockMapBoundsOf(const std::filesystem::path& file);

	/// Maps in folders, as <folder>/<map>.bsp, first folder first
	class MapFolderCatalog final : public IslandCatalog
	{
	public:
		explicit MapFolderCatalog(std::vector<std::filesystem::path> folders) : folders_(std::move(folders)) {}

		std::expected<partition::Bounds, std::string> BoundsOf(std::string_view map) const override;

	private:
		std::vector<std::filesystem::path> folders_;
		mutable std::mutex mutex_;
		mutable std::map<std::string, partition::Bounds, std::less<>> found_;
	};
}
