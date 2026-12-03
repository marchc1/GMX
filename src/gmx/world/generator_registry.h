#pragma once

#include "gmx/world/generator.h"
#include "gmx/world/keyvalue_text.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gmx::world
{
	/// Where BSP-inserts' maps are, for their sizes
	class BspInsertCatalog
	{
	public:
		virtual ~BspInsertCatalog() = default;

		/// The map's world model bounds, unturned
		virtual std::expected<partition::Bounds, std::string> BoundsOf(std::string_view map) const = 0;
	};

	/// What a generator can look things up in while it's made from its settings
	struct GeneratorContext
	{
		const BspInsertCatalog* bspInserts = nullptr;
		/// Of the layers it reads, in order
		std::vector<const Generator*> reads;
		/// A file in the map's pakfile, by its name there. Unset where there's no map
		std::function<std::optional<std::vector<std::uint8_t>>(std::string_view name)> mapFile;
	};

	using GeneratorFactory =
		std::function<std::expected<std::unique_ptr<Generator>, std::string>(const KeyValues& settings, const GeneratorContext&)>;

	class GeneratorRegistry
	{
	public:
		/// false if the name is taken
		bool Add(std::string name, GeneratorFactory factory);

		std::expected<std::unique_ptr<Generator>, std::string> Make(std::string_view name, const KeyValues& settings,
			const GeneratorContext& context) const;

		std::vector<std::string> Names() const;

	private:
		std::map<std::string, GeneratorFactory, std::less<>> factories_;
	};

	void AddBuiltInGenerators(GeneratorRegistry& registry);

	/// flat, noise, heightmap, sea, paths, footprints, scatter, island and island_grid
	const GeneratorRegistry& BuiltInGenerators();
}
