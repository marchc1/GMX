#include "gmx/patching/site.h"

#include <gtest/gtest.h>

#include <array>

using namespace gmx;

namespace
{
	constexpr Target LinuxDev = {Os::Linux, Branch::Dev, Arch::X64, Side::Dedicated};
	constexpr Target LinuxPublic = {Os::Linux, Branch::Public, Arch::X64, Side::Dedicated};
	constexpr Target WindowsClient = {Os::Windows, Branch::Prerelease, Arch::X64, Side::Client};

	constexpr Value<int> Slot = Value<int>("slot")
		.With({Os::Windows}, 20)
		.With({Os::Linux, Branch::Any, Arch::X64}, 21)
		.With({Os::Linux, Branch::Dev, Arch::X64, Side::Dedicated}, 22);

	std::uintptr_t AddressOf(const auto& bytes)
	{
		return reinterpret_cast<std::uintptr_t>(bytes.data());
	}
}

TEST(Target, FitsWhatItNames)
{
	EXPECT_TRUE((Target{Os::Linux}).Fits(LinuxDev));
	EXPECT_FALSE((Target{Os::Windows}).Fits(LinuxDev));
	EXPECT_TRUE((Target{}).Fits(LinuxDev));
	EXPECT_FALSE((Target{Os::Linux, Branch::Public}).Fits(LinuxDev));
	EXPECT_TRUE((Target{Os::Linux, Branch::Public}).FitsOtherBranch(LinuxDev));
	EXPECT_FALSE((Target{Os::Windows, Branch::Public}).FitsOtherBranch(LinuxDev));
}

TEST(Target, BranchesByName)
{
	EXPECT_EQ(BranchNamed("dev"), Branch::Dev);
	EXPECT_EQ(BranchNamed("prerelease"), Branch::Prerelease);
	EXPECT_EQ(BranchNamed("x86-64"), Branch::X86_64);
	EXPECT_EQ(BranchNamed("public"), Branch::Public);
	EXPECT_EQ(BranchNamed("something-new"), Branch::Public);
}

TEST(Value, MostSpecificWins)
{
	EXPECT_EQ(Slot.Get(WindowsClient).value(), 20);
	EXPECT_EQ(Slot.Get(LinuxPublic).value(), 21);
	EXPECT_EQ(Slot.Get(LinuxDev).value(), 22);
}

TEST(Value, BorrowsAnotherBranchOnly)
{
	constexpr auto devOnly = Value<int>("dev only").With({Os::Linux, Branch::Dev, Arch::X64}, 7);
	EXPECT_EQ(devOnly.Get(LinuxPublic).value(), 7);
	EXPECT_FALSE(devOnly.Get(WindowsClient));
	EXPECT_FALSE(devOnly.Get({Os::Linux, Branch::Public, Arch::X86, Side::Dedicated}));
}

TEST(Site, FindsTheBuildsPattern)
{
	std::array<std::byte, 8> code{std::byte{0x90}, std::byte{0x55}, std::byte{0x48}, std::byte{0x89}, std::byte{0xE5},
		std::byte{0x48}, std::byte{0x8B}, std::byte{0xC3}};
	constexpr auto site = Site("test")
		.WithSignature({Os::Windows}, "48 8B C3")
		.WithSignature({Os::Linux}, "48 89 E5", 1);

	auto windows = site.ResolveIn(code, WindowsClient);
	ASSERT_TRUE(windows) << windows.error();
	EXPECT_EQ(windows->Address(), AddressOf(code) + 5);

	auto onLinux = site.ResolveIn(code, LinuxDev);
	ASSERT_TRUE(onLinux) << onLinux.error();
	EXPECT_EQ(onLinux->Match(), AddressOf(code) + 2);
	EXPECT_EQ(onLinux->Address(), AddressOf(code) + 1);
}

TEST(Site, ChecksItsPatternAtAnAddress)
{
	std::array<std::byte, 6> code{std::byte{0x8B}, std::byte{0x05}, std::byte{0x10}, std::byte{0x00}, std::byte{0x00},
		std::byte{0x00}};
	constexpr auto site = Site("test").WithSignature({}, "8B 05 {global:rel32}");

	auto found = site.ResolveAt(AddressOf(code), LinuxDev);
	ASSERT_TRUE(found) << found.error();
	EXPECT_EQ(found->Capture<std::uintptr_t>("global").value(), AddressOf(code) + 6 + 0x10);
	EXPECT_FALSE(site.ResolveAt(AddressOf(code) + 1, LinuxDev));
}

TEST(Site, TriesEachBorrowedPattern)
{
	std::array<std::byte, 3> code{std::byte{0x48}, std::byte{0x8B}, std::byte{0xC3}};
	constexpr auto site = Site("test")
		.WithSignature({Os::Linux, Branch::Dev}, "48 8B C4")
		.WithSignature({Os::Linux, Branch::Prerelease}, "48 8B C3");

	auto found = site.ResolveIn(code, LinuxPublic);
	ASSERT_TRUE(found) << found.error();
	EXPECT_EQ(found->Address(), AddressOf(code));
}
