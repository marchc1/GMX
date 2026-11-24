#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gmx
{
	/// A byte pattern like "48 8B 05 ?? ?? ?? ?? 48 85 C0"
	class Signature
	{
	public:
		static std::expected<Signature, std::string> Parse(std::string_view pattern);

		std::vector<std::size_t> FindAll(std::span<const std::byte> haystack) const;

		/// Fails on zero matches and on more than one
		std::expected<std::size_t, std::string> FindUnique(std::span<const std::byte> haystack) const;

		/// Whether bytes starts with this pattern
		bool MatchesStartOf(std::span<const std::byte> bytes) const;

		std::size_t Size() const { return bytes_.size(); }

	private:
		explicit Signature(std::vector<std::optional<std::byte>> bytes);

		std::vector<std::optional<std::byte>> bytes_;
	};
}
