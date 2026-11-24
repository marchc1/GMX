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
