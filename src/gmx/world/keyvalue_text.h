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

	/// Nested blocks, as detail.vbsp holds: key { key value key { ... } }
	struct KeyValueNode
	{
		std::string key;
		std::string value;
		std::vector<KeyValueNode> children;
		bool block = false;

		/// The first child with this key, any case
		const KeyValueNode* Child(std::string_view name) const;
		std::optional<double> Number(std::string_view name) const;
	};

	/// The text's top level blocks are the root's children. Blocks nested more than 32 deep are left out
	KeyValueNode ParseKeyValueTree(std::string_view text);

	/// Every number in text, in order, skipping spaces and brackets: "[1 0 0 256] 0.25" is five
	std::vector<double> NumbersIn(std::string_view text);
}
