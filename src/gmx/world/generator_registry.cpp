#include "gmx/world/generator_registry.h"

#include "gmx/world/flat_ground.h"
#include "gmx/world/footprints.h"
#include "gmx/world/heightmap_ground.h"
#include "gmx/world/noise_ground.h"
#include "gmx/world/paths.h"
#include "gmx/world/scatter.h"
#include "gmx/world/sea.h"
#include "gmx/world/bsp_insert_generators.h"

#include <format>

namespace gmx::world
{
	const ChunkContent* LayerReads::Of(std::string_view layer) const
	{
		auto found = layers_.find(layer);
		return found == layers_.end() ? nullptr : found->second;
	}

	void LayerReads::Add(std::string name, const ChunkContent* content)
	{
		layers_[std::move(name)] = content;
	}

	bool GeneratorRegistry::Add(std::string name, GeneratorFactory factory)
	{
		return factories_.emplace(std::move(name), std::move(factory)).second;
	}

	std::expected<std::unique_ptr<Generator>, std::string> GeneratorRegistry::Make(std::string_view name,
		const KeyValues& settings, const GeneratorContext& context) const
	{
		auto found = factories_.find(name);
		if (found == factories_.end())
		{
			std::string known;
			for (const auto& [each, factory] : factories_)
				known += known.empty() ? each : ", " + each;
			return std::unexpected(std::format("unknown generator \"{}\" (known: {})", name, known));
		}
		auto made = found->second(settings, context);
		if (!made)
			return std::unexpected(std::format("{}: {}", name, made.error()));
		return made;
	}

	std::vector<std::string> GeneratorRegistry::Names() const
	{
		std::vector<std::string> names;
		for (const auto& [name, factory] : factories_)
			names.push_back(name);
		return names;
	}

	void AddBuiltInGenerators(GeneratorRegistry& registry)
	{
		registry.Add("flat", &MakeFlatGenerator);
		registry.Add("noise", &MakeNoiseGenerator);
		registry.Add("heightmap", &MakeHeightmapGenerator);
		registry.Add("sea", &MakeSeaGenerator);
		registry.Add("paths", &MakePathsGenerator);
		registry.Add("footprints", &MakeFootprintsGenerator);
		registry.Add("scatter", &MakeScatterGenerator);
		registry.Add("island", &MakeBspInsertGenerator);
		registry.Add("island_grid", &MakeBspInsertGridGenerator);
	}

	const GeneratorRegistry& BuiltInGenerators()
	{
		static const GeneratorRegistry registry = [] {
			GeneratorRegistry made;
			AddBuiltInGenerators(made);
			return made;
		}();
		return registry;
	}
}
