#pragma once

#include "gmx/world/generator_registry.h"
#include "gmx/world/triangle_mesh.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace gmx::world
{
	/// The world model's bounds from the start of a stock BSP: its header and first model
	std::expected<partition::Bounds, std::string> StockMapBounds(std::span<const std::uint8_t> header,
		std::span<const std::uint8_t> firstModel);

	/// Reads only what StockMapBounds needs
	std::expected<partition::Bounds, std::string> StockMapBoundsOf(const std::filesystem::path& file);

	struct StockMapSky
	{
		/// Brushes with sky on a side, by index
		std::vector<std::uint32_t> brushes;
		/// The 3D skybox's brushes: any touching a leaf in its sky_camera's area. Sorted
		std::vector<std::uint32_t> skybox;
		std::uint32_t brushCount = 0;
	};

	/// The brushes sealing a stock map (any with a sky side) and its 3D skybox's
	std::expected<StockMapSky, std::string> StockMapSkyOf(const std::filesystem::path& file);

	/// A stock map's pakfile lump, empty when it has none
	std::expected<std::vector<std::uint8_t>, std::string> StockMapPakfileOf(const std::filesystem::path& file);

	/// What a map's file can't hold, kept beside it: a stock BSP has no mesh, and no props at double positions or scaled.
	/// In the map's coordinates
	struct MapAdditions
	{
		TriangleMesh mesh;
		std::vector<Prop> props;
	};

	/// A map known by name that isn't in a maps folder, as a GMX map's brushwork written out to the cache. Found before
	/// the folders
	void RegisterMapFile(std::string map, std::filesystem::path file, std::shared_ptr<const MapAdditions> additions = nullptr);
	std::optional<std::filesystem::path> RegisteredMapFile(std::string_view map);
	/// Null for a map without any, or forgotten
	std::shared_ptr<const MapAdditions> RegisteredMapAdditions(std::string_view map);
	/// Lets a registered map's additions go, for ones made again whenever they're needed
	void ForgetMapAdditions(std::string_view map);

	/// Maps in folders, as <folder>/<map>.bsp, first folder first
	class MapFolderCatalog final : public BspInsertCatalog
	{
	public:
		explicit MapFolderCatalog(std::vector<std::filesystem::path> folders) : folders_(std::move(folders)) {}

		std::expected<partition::Bounds, std::string> BoundsOf(std::string_view map) const override;

		std::expected<std::filesystem::path, std::string> PathOf(std::string_view map) const;

		/// Every map in the folders, by name, sorted
		std::vector<std::string> MapNames() const;

	private:
		std::vector<std::filesystem::path> folders_;
		mutable std::mutex mutex_;
		mutable std::map<std::string, partition::Bounds, std::less<>> found_;
	};
}
