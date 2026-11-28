#include "gmx/world/keyvalue_text.h"

#include <charconv>

namespace gmx::world
{
	std::optional<std::string_view> KeyValues::Get(std::string_view key) const
	{
		for (const auto& [k, v] : pairs)
		{
			if (k == key)
				return v;
		}
		return std::nullopt;
	}

	std::optional<double> KeyValues::Number(std::string_view key) const
	{
		auto text = Get(key);
		if (!text)
			return std::nullopt;
		auto begin = text->data();
		auto end = begin + text->size();
		while (begin != end && *begin == ' ')
			++begin;
		double value = 0.0;
		auto [rest, error] = std::from_chars(begin, end, value);
		if (error != std::errc() || rest == begin)
			return std::nullopt;
		return value;
	}

	std::vector<double> NumbersIn(std::string_view text)
	{
		std::vector<double> numbers;
		auto at = text.data();
		auto end = at + text.size();
		while (at != end)
		{
			if (*at == ' ' || *at == '[' || *at == ']' || *at == '\t')
			{
				++at;
				continue;
			}
			double value = 0.0;
			auto [rest, error] = std::from_chars(at, end, value);
			if (error != std::errc())
				break;
			numbers.push_back(value);
			at = rest;
		}
		return numbers;
	}

	std::vector<KeyValues> ParseKeyValueBlocks(std::string_view text)
	{
		std::vector<KeyValues> blocks;
		std::optional<KeyValues> current;
		std::optional<std::string> key;
		for (std::size_t i = 0; i < text.size(); ++i)
		{
			char c = text[i];
			if (c == '\0')
				break;
			if (c == '{')
			{
				current.emplace();
				key.reset();
			}
			else if (c == '}')
			{
				if (current)
					blocks.push_back(std::move(*current));
				current.reset();
			}
			else if (c == '"')
			{
				auto close = text.find('"', i + 1);
				if (close == std::string_view::npos)
					break;
				std::string token(text.substr(i + 1, close - i - 1));
				i = close;
				if (!current)
					continue;
				if (!key)
					key = std::move(token);
				else
				{
					current->pairs.emplace_back(std::move(*key), std::move(token));
					key.reset();
				}
			}
		}
		return blocks;
	}
}
