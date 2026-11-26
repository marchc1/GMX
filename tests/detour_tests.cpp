#include "gmx/hooking/detour.h"

#include <gtest/gtest.h>

#ifdef _MSC_VER
#define GMX_NOINLINE __declspec(noinline)
#else
#define GMX_NOINLINE __attribute__((noinline))
#endif

namespace
{
	// volatile keeps it long enough to hook and stops it being folded
	GMX_NOINLINE int Multiply(int a, int b)
	{
		volatile int result = a * b;
		return result;
	}

	int (*volatile multiply)(int, int) = &Multiply;

	int AddInstead(int a, int b)
	{
		return a + b;
	}

	GMX_NOINLINE int Square(int a)
	{
		volatile int result = a * a;
		return result;
	}

	int (*volatile square)(int) = &Square;

	int Negate(int a)
	{
		return -a;
	}
}

TEST(Detour, RedirectsAndRestores)
{
	auto detour = gmx::Detour::Create(reinterpret_cast<void*>(&Multiply), reinterpret_cast<void*>(&AddInstead));
	ASSERT_TRUE(detour) << detour.error();

	ASSERT_TRUE(detour->Enable());
	EXPECT_EQ(multiply(6, 7), 13);
	EXPECT_EQ(detour->Original<int (*)(int, int)>()(6, 7), 42);

	ASSERT_TRUE(detour->Disable());
	EXPECT_EQ(multiply(6, 7), 42);
}

TEST(Detour, RemovedWhenDestroyed)
{
	{
		auto detour = gmx::Detour::Create(reinterpret_cast<void*>(&Multiply), reinterpret_cast<void*>(&AddInstead));
		ASSERT_TRUE(detour) << detour.error();
		ASSERT_TRUE(detour->Enable());
	}

	EXPECT_EQ(multiply(6, 7), 42);

	// the target is free to hook again
	auto again = gmx::Detour::Create(reinterpret_cast<void*>(&Multiply), reinterpret_cast<void*>(&AddInstead));
	EXPECT_TRUE(again) << again.error();
}

TEST(Detour, SurvivesMove)
{
	auto created = gmx::Detour::Create(reinterpret_cast<void*>(&Multiply), reinterpret_cast<void*>(&AddInstead));
	ASSERT_TRUE(created) << created.error();

	gmx::Detour moved = std::move(*created);
	ASSERT_TRUE(moved.Enable());
	EXPECT_EQ(multiply(6, 7), 13);
}

TEST(Detour, RejectsNullTarget)
{
	EXPECT_FALSE(gmx::Detour::Create(nullptr, reinterpret_cast<void*>(&AddInstead)));
}

TEST(Detour, FollowsTheSwitch)
{
	gmx::Detour::FollowSwitch(true);
	auto followed = gmx::Detour::Create(reinterpret_cast<void*>(&Multiply), reinterpret_cast<void*>(&AddInstead));
	auto always = gmx::Detour::Create(reinterpret_cast<void*>(&Square), reinterpret_cast<void*>(&Negate));
	ASSERT_TRUE(followed) << followed.error();
	ASSERT_TRUE(always) << always.error();
	ASSERT_TRUE(followed->Enable());
	ASSERT_TRUE(always->EnableAlways());
	EXPECT_EQ(multiply(6, 7), 13);

	ASSERT_TRUE(gmx::Detour::Switch(false));
	EXPECT_EQ(multiply(6, 7), 42);
	EXPECT_EQ(square(5), -5);

	ASSERT_TRUE(gmx::Detour::Switch(true));
	EXPECT_EQ(multiply(6, 7), 13);

	// enabled while off: hooked once the switch is on
	ASSERT_TRUE(followed->Disable());
	ASSERT_TRUE(gmx::Detour::Switch(false));
	ASSERT_TRUE(followed->Enable());
	EXPECT_EQ(multiply(6, 7), 42);
	ASSERT_TRUE(gmx::Detour::Switch(true));
	EXPECT_EQ(multiply(6, 7), 13);

	// disabled stays out of it
	ASSERT_TRUE(followed->Disable());
	ASSERT_TRUE(gmx::Detour::Switch(false));
	ASSERT_TRUE(gmx::Detour::Switch(true));
	EXPECT_EQ(multiply(6, 7), 42);
	EXPECT_EQ(square(5), -5);
}
