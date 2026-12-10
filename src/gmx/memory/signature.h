#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gmx
{
	/// What a capture reads from the matched bytes
	enum class CaptureKind
	{
		/// A rel32 operand that ends its instruction: the address it points at
		Rel32,
		I32,
		U32,
		I8,
		U8,
	};

	struct Capture
	{
		std::string name;
		std::size_t offset = 0;
		CaptureKind kind = CaptureKind::I32;
	};

	/// A byte pattern like "48 8B 05 ?? ?? ?? ?? 48 85 C0". A named capture stands for the bytes it reads, wildcards in the
	/// match: "48 8B 05 {clients:rel32} 48 85 C0", "48 8B 80 {channel:i32}", "FF 50 {slot:u8}"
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

		const std::vector<Capture>& Captures() const { return captures_; }

		/// A capture's value in the bytes matched at match. Rel32 is an address, the rest their integers
		std::expected<std::int64_t, std::string> Read(std::uintptr_t match, std::string_view name) const;

	private:
		Signature(std::vector<std::optional<std::byte>> bytes, std::vector<Capture> captures);

		std::vector<std::optional<std::byte>> bytes_;
		std::vector<Capture> captures_;
	};
}
