#include "gmx/memory/signature.h"

#include <gtest/gtest.h>

#include <array>

namespace
{
	template <std::size_t N>
	std::array<std::byte, N> Bytes(const unsigned char (&values)[N])
	{
		std::array<std::byte, N> bytes{};
		for (std::size_t i = 0; i < N; ++i)
			bytes[i] = static_cast<std::byte>(values[i]);
		return bytes;
	}
}

TEST(Signature, ParsesBytesAndWildcards)
{
	auto signature = gmx::Signature::Parse("48 8B ?? ? C3");
	ASSERT_TRUE(signature) << signature.error();
	EXPECT_EQ(signature->Size(), 5u);
}

TEST(Signature, RejectsBadPatterns)
{
	EXPECT_FALSE(gmx::Signature::Parse(""));
	EXPECT_FALSE(gmx::Signature::Parse("   "));
	EXPECT_FALSE(gmx::Signature::Parse("4G"));
	EXPECT_FALSE(gmx::Signature::Parse("488B"));
	EXPECT_FALSE(gmx::Signature::Parse("8"));
	EXPECT_FALSE(gmx::Signature::Parse("?? 48"));
	EXPECT_FALSE(gmx::Signature::Parse("48 ??"));
}

TEST(Signature, WildcardsMatchAnything)
{
	auto haystack = Bytes({0x90, 0x48, 0x8B, 0x05, 0xC3, 0x90});
	auto signature = gmx::Signature::Parse("48 ?? ?? C3").value();

	auto offset = signature.FindUnique(haystack);
	ASSERT_TRUE(offset) << offset.error();
	EXPECT_EQ(*offset, 1u);
}

TEST(Signature, FindsEveryMatch)
{
	auto haystack = Bytes({0xAA, 0xBB, 0xAA, 0xBB, 0xAA});
	auto signature = gmx::Signature::Parse("AA BB").value();

	EXPECT_EQ(signature.FindAll(haystack), (std::vector<std::size_t>{0, 2}));
}

TEST(Signature, FindsOverlappingMatches)
{
	auto haystack = Bytes({0xAA, 0xAA, 0xAA});
	auto signature = gmx::Signature::Parse("AA AA").value();

	EXPECT_EQ(signature.FindAll(haystack), (std::vector<std::size_t>{0, 1}));
}

TEST(Signature, FindUniqueFailsOnNoMatch)
{
	auto haystack = Bytes({0x01, 0x02, 0x03});
	EXPECT_FALSE(gmx::Signature::Parse("04").value().FindUnique(haystack));
}

TEST(Signature, FindUniqueFailsOnAmbiguousMatch)
{
	auto haystack = Bytes({0x01, 0x02, 0x01, 0x02});
	EXPECT_FALSE(gmx::Signature::Parse("01 02").value().FindUnique(haystack));
}

TEST(Signature, LongerThanHaystack)
{
	auto haystack = Bytes({0x01});
	EXPECT_TRUE(gmx::Signature::Parse("01 02").value().FindAll(haystack).empty());
}

TEST(Signature, CapturesReadTheirBytes)
{
	auto haystack = Bytes({0x90, 0x48, 0x8B, 0x05, 0x10, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x80, 0xF8, 0xFF, 0xFF, 0xFF, 0xFF, 0x50, 0x28});
	auto signature = gmx::Signature::Parse("48 8B 05 {clients:rel32} 48 8B 80 {channel:i32} FF 50 {slot:u8}");
	ASSERT_TRUE(signature) << signature.error();
	EXPECT_EQ(signature->Size(), 17u);

	auto offset = signature->FindUnique(haystack);
	ASSERT_TRUE(offset) << offset.error();
	auto match = reinterpret_cast<std::uintptr_t>(haystack.data()) + *offset;

	EXPECT_EQ(signature->Read(match, "clients").value(), static_cast<std::int64_t>(match + 3 + 4 + 0x10));
	EXPECT_EQ(signature->Read(match, "channel").value(), -8);
	EXPECT_EQ(signature->Read(match, "slot").value(), 0x28);
	EXPECT_FALSE(signature->Read(match, "missing"));
}

TEST(Signature, CapturesMayStartOrEndAPattern)
{
	EXPECT_TRUE(gmx::Signature::Parse("{start:u8} 48"));
	EXPECT_TRUE(gmx::Signature::Parse("48 {end:i32}"));
}

TEST(Signature, RejectsBadCaptures)
{
	EXPECT_FALSE(gmx::Signature::Parse("48 {x:i16}"));
	EXPECT_FALSE(gmx::Signature::Parse("48 {:i32}"));
	EXPECT_FALSE(gmx::Signature::Parse("48 {x} C3"));
	EXPECT_FALSE(gmx::Signature::Parse("48 {x:i32 C3"));
	EXPECT_FALSE(gmx::Signature::Parse("48 {x:u8} {x:u8}"));
}
