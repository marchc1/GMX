#include "gmx/memory/signature.h"

#include "gmx/memory/code.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <ranges>

namespace gmx
{
	Signature::Signature(std::vector<std::optional<std::byte>> bytes, std::vector<Capture> captures)
		: bytes_(std::move(bytes)), captures_(std::move(captures))
	{
	}

	namespace
	{
		struct CaptureType
		{
			std::string_view name;
			CaptureKind kind;
			std::size_t size;
		};

		constexpr CaptureType CaptureTypes[] = {
			{"rel32", CaptureKind::Rel32, 4},
			{"i32", CaptureKind::I32, 4},
			{"u32", CaptureKind::U32, 4},
			{"i8", CaptureKind::I8, 1},
			{"u8", CaptureKind::U8, 1},
		};
	}

	std::expected<Signature, std::string> Signature::Parse(std::string_view pattern)
	{
		std::vector<std::optional<std::byte>> bytes;
		std::vector<Capture> captures;
		// a capture's bytes aren't loose wildcards: a pattern may start or end with one
		std::vector<bool> captured;

		for (auto part : pattern | std::views::split(' '))
		{
			std::string_view token(part.begin(), part.end());
			if (token.empty())
				continue;

			if (token.front() == '{')
			{
				auto colon = token.find(':');
				if (token.back() != '}' || colon == std::string_view::npos || colon == 1)
					return std::unexpected(std::format("bad capture '{}' in signature '{}'", token, pattern));
				auto name = token.substr(1, colon - 1);
				auto kind = token.substr(colon + 1, token.size() - colon - 2);
				auto type = std::ranges::find(CaptureTypes, kind, &CaptureType::name);
				if (type == std::end(CaptureTypes))
					return std::unexpected(std::format("unknown capture kind '{}' in signature '{}'", kind, pattern));
				if (std::ranges::contains(captures, name, &Capture::name))
					return std::unexpected(std::format("capture '{}' twice in signature '{}'", name, pattern));
				captures.push_back({std::string(name), bytes.size(), type->kind});
				bytes.insert(bytes.end(), type->size, std::nullopt);
				captured.insert(captured.end(), type->size, true);
				continue;
			}

			if (token == "?" || token == "??")
			{
				bytes.emplace_back(std::nullopt);
				captured.push_back(false);
				continue;
			}

			unsigned int value = 0;
			auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value, 16);
			if (token.size() != 2 || error != std::errc{} || end != token.data() + token.size())
				return std::unexpected(std::format("bad byte '{}' in signature '{}'", token, pattern));

			bytes.emplace_back(static_cast<std::byte>(value));
			captured.push_back(false);
		}

		if (bytes.empty())
			return std::unexpected("empty signature");
		auto loose = [&](std::size_t i) { return !bytes[i] && !captured[i]; };
		if (loose(0) || loose(bytes.size() - 1))
			return std::unexpected(std::format("signature '{}' starts or ends with a wildcard", pattern));

		return Signature(std::move(bytes), std::move(captures));
	}

	std::expected<std::int64_t, std::string> Signature::Read(std::uintptr_t match, std::string_view name) const
	{
		auto capture = std::ranges::find(captures_, name, &Capture::name);
		if (capture == captures_.end())
			return std::unexpected(std::format("no capture '{}'", name));
		auto at = match + capture->offset;
		switch (capture->kind)
		{
		case CaptureKind::Rel32:
			return static_cast<std::int64_t>(RelativeTarget(at));
		case CaptureKind::I32:
			return ReadAt<std::int32_t>(at);
		case CaptureKind::U32:
			return ReadAt<std::uint32_t>(at);
		case CaptureKind::I8:
			return ReadAt<std::int8_t>(at);
		case CaptureKind::U8:
			return ReadAt<std::uint8_t>(at);
		}
		return std::unexpected("unknown capture kind");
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
