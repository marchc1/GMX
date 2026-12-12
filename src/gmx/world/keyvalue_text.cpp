#include "gmx/world/keyvalue_text.h"

#include <algorithm>
#include <cctype>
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

	namespace
	{
		std::string Lower(std::string_view text)
		{
			std::string out(text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		std::vector<std::string> Tokens(std::string_view text)
		{
			std::vector<std::string> tokens;
			std::size_t i = 0;
			while (i < text.size())
			{
				char c = text[i];
				if (std::isspace(static_cast<unsigned char>(c)))
					++i;
				else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/')
				{
					while (i < text.size() && text[i] != '\n')
						++i;
				}
				else if (c == '{' || c == '}')
				{
					tokens.emplace_back(1, c);
					++i;
				}
				else if (c == '"')
				{
					auto end = text.find('"', i + 1);
					if (end == std::string_view::npos)
						end = text.size();
					tokens.emplace_back(text.substr(i + 1, end - i - 1));
					i = end + 1;
				}
				else
				{
					auto start = i;
					while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i])) && text[i] != '{' && text[i] != '}' && text[i] != '"')
						++i;
					tokens.emplace_back(text.substr(start, i - start));
				}
			}
			return tokens;
		}

		/// Deeper blocks are skipped. detail.vbsp's go four deep
		constexpr int MaxDepth = 32;

		/// Past the block whose "{" was just read, without looking inside it
		void SkipBlock(const std::vector<std::string>& tokens, std::size_t& at)
		{
			std::size_t open = 1;
			for (; at < tokens.size() && open > 0; ++at)
			{
				if (tokens[at] == "{")
					++open;
				else if (tokens[at] == "}")
					--open;
			}
		}

		void ParseChildren(const std::vector<std::string>& tokens, std::size_t& at, KeyValueNode& parent, int depth)
		{
			while (at < tokens.size() && tokens[at] != "}")
			{
				KeyValueNode node;
				node.key = tokens[at++];
				if (at < tokens.size() && tokens[at] == "{")
				{
					++at;
					if (depth >= MaxDepth)
					{
						SkipBlock(tokens, at);
						continue;
					}
					node.block = true;
					ParseChildren(tokens, at, node, depth + 1);
					if (at < tokens.size())
						++at;
				}
				else if (at < tokens.size())
					node.value = tokens[at++];
				parent.children.push_back(std::move(node));
			}
		}
	}

	const KeyValueNode* KeyValueNode::Child(std::string_view name) const
	{
		auto lower = Lower(name);
		for (const auto& child : children)
		{
			if (Lower(child.key) == lower)
				return &child;
		}
		return nullptr;
	}

	std::optional<double> KeyValueNode::Number(std::string_view name) const
	{
		const auto* child = Child(name);
		if (!child || child->block)
			return std::nullopt;
		auto numbers = NumbersIn(child->value);
		return numbers.empty() ? std::nullopt : std::optional<double>(numbers[0]);
	}

	KeyValueNode ParseKeyValueTree(std::string_view text)
	{
		auto tokens = Tokens(text);
		KeyValueNode root;
		std::size_t at = 0;
		ParseChildren(tokens, at, root, 0);
		return root;
	}
}
