#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The text the entity lump and the world lump hold: { "key" "value" ... } blocks

namespace gmx::world
{
	struct KeyValues
	{
		std::vector<std::pair<std::string, std::string>> pairs;

		std::optional<std::string_view> Get(std::string_view key) const;
		std::optional<double> Number(std::string_view key) const;
	};

	std::vector<KeyValues> ParseKeyValueBlocks(std::string_view text);

	/// Every number in text, in order, skipping spaces and brackets: "[1 0 0 256] 0.25" is five
	std::vector<double> NumbersIn(std::string_view text);
}
