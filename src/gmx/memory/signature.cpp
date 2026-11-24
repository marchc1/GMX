#include "gmx/memory/signature.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <ranges>

namespace gmx
{
	Signature::Signature(std::vector<std::optional<std::byte>> bytes)
		: bytes_(std::move(bytes))
	{
	}

	std::expected<Signature, std::string> Signature::Parse(std::string_view pattern)
	{
		std::vector<std::optional<std::byte>> bytes;

		for (auto part : pattern | std::views::split(' '))
		{
			std::string_view token(part.begin(), part.end());
			if (token.empty())
				continue;

			if (token == "?" || token == "??")
			{
				bytes.emplace_back(std::nullopt);
				continue;
			}

			unsigned int value = 0;
			auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value, 16);
			if (token.size() != 2 || error != std::errc{} || end != token.data() + token.size())
				return std::unexpected(std::format("bad byte '{}' in signature '{}'", token, pattern));

			bytes.emplace_back(static_cast<std::byte>(value));
		}

		if (bytes.empty())
			return std::unexpected("empty signature");
		if (!bytes.front() || !bytes.back())
			return std::unexpected(std::format("signature '{}' starts or ends with a wildcard", pattern));

		return Signature(std::move(bytes));
	}

	namespace
	{
		bool Matches(std::byte actual, const std::optional<std::byte>& expected)
		{
			return !expected || *expected == actual;
		}
	}

	bool Signature::MatchesStartOf(std::span<const std::byte> bytes) const
	{
		return bytes.size() >= bytes_.size() && std::equal(bytes_.begin(), bytes_.end(), bytes.begin(),
			[](const std::optional<std::byte>& expected, std::byte actual) { return Matches(actual, expected); });
	}

	std::vector<std::size_t> Signature::FindAll(std::span<const std::byte> haystack) const
	{
		auto matches = [](std::byte actual, const std::optional<std::byte>& expected) { return Matches(actual, expected); };

		std::vector<std::size_t> offsets;
		auto from = haystack.begin();
		while (true)
		{
			auto found = std::search(from, haystack.end(), bytes_.begin(), bytes_.end(), matches);
			if (found == haystack.end())
				return offsets;

			offsets.push_back(static_cast<std::size_t>(found - haystack.begin()));
			from = found + 1;
		}
	}

	std::expected<std::size_t, std::string> Signature::FindUnique(std::span<const std::byte> haystack) const
	{
		auto offsets = FindAll(haystack);
		if (offsets.empty())
			return std::unexpected("no match");
		if (offsets.size() > 1)
			return std::unexpected(std::format("{} matches, expected one", offsets.size()));

		return offsets.front();
	}
}
