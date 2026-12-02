#include "gmx/world/vmt.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <vector>

namespace gmx::world
{
	namespace
	{
		std::string Lower(std::string_view text)
		{
			std::string out(text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		/// Quoted strings, bare words and braces, skipping // comments
		std::vector<std::string> Tokens(std::string_view text)
		{
			std::vector<std::string> out;
			std::size_t i = 0;
			while (i < text.size())
			{
				char c = text[i];
				if (std::isspace(static_cast<unsigned char>(c)))
				{
					++i;
					continue;
				}
				if (c == '/' && i + 1 < text.size() && text[i + 1] == '/')
				{
					i = text.find('\n', i);
					if (i == std::string_view::npos)
						break;
					continue;
				}
				if (c == '{' || c == '}')
				{
					out.emplace_back(1, c);
					++i;
					continue;
				}
				if (c == '"')
				{
					auto end = text.find('"', i + 1);
					if (end == std::string_view::npos)
						end = text.size();
					out.emplace_back(text.substr(i + 1, end - i - 1));
					i = end + 1;
					continue;
				}
				auto end = i;
				while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end])) && text[end] != '{' && text[end] != '}' &&
					text[end] != '"')
					++end;
				out.emplace_back(text.substr(i, end - i));
				i = end;
			}
			return out;
		}

		/// From the token after a "{" to its "}", keys and values into parameters; a "{" after a key skips that block,
		/// or reads it into blocks when it's one asked for
		std::size_t ReadBlock(const std::vector<std::string>& tokens, std::size_t at, std::map<std::string, std::string, std::less<>>& parameters,
			std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>>* blocks)
		{
			while (at < tokens.size() && tokens[at] != "}")
			{
				auto key = Lower(tokens[at++]);
				if (at < tokens.size() && tokens[at] == "{")
				{
					std::map<std::string, std::string, std::less<>> inner;
					at = ReadBlock(tokens, at + 1, inner, nullptr);
					if (blocks)
						(*blocks)[key] = std::move(inner);
					continue;
				}
				if (at < tokens.size())
					parameters[key] = tokens[at++];
			}
			return at + 1;
		}
	}

	std::optional<std::string_view> Vmt::Get(std::string_view key) const
	{
		auto found = parameters.find(key);
		if (found == parameters.end())
			return std::nullopt;
		return found->second;
	}

	std::optional<double> Vmt::Number(std::string_view key) const
	{
		auto text = Get(key);
		if (!text)
			return std::nullopt;
		double value = 0.0;
		auto begin = text->data();
		while (begin < text->data() + text->size() && (*begin == ' ' || *begin == '['))
			++begin;
		if (std::from_chars(begin, text->data() + text->size(), value).ec != std::errc{})
			return std::nullopt;
		return value;
	}

	bool Vmt::Flag(std::string_view key) const
	{
		auto value = Number(key);
		return value && *value != 0.0;
	}

	std::expected<Vmt, std::string> ParseVmt(std::string_view text)
	{
		auto tokens = Tokens(text);
		if (tokens.size() < 2 || tokens[1] != "{")
			return std::unexpected("not a material: a shader name then a block");
		Vmt out;
		out.shader = Lower(tokens[0]);
		std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>> blocks;
		ReadBlock(tokens, 2, out.parameters, &blocks);
		if (out.shader == "patch")
		{
			if (auto include = out.parameters.find("include"); include != out.parameters.end())
				out.include = include->second;
			out.parameters.clear();
			for (const auto* name : {"insert", "replace"})
			{
				if (auto block = blocks.find(name); block != blocks.end())
					for (const auto& [key, value] : block->second)
						out.parameters[key] = value;
			}
		}
		return out;
	}

	Vmt Patched(const Vmt& included, const Vmt& patch)
	{
		auto out = included;
		for (const auto& [key, value] : patch.parameters)
			out.parameters[key] = value;
		return out;
	}
}
