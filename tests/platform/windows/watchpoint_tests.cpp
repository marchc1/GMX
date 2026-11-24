#include "gmx/platform/watchpoints.h"

#include "fixtures/test_module_writer.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <windows.h>

using gmx::platform::WriteWatchpoints;

namespace
{
	/// Writes happen in another module, like game code would
	class Watchpoints : public testing::Test
	{
	protected:
		void SetUp() override
		{
			module_ = LoadLibraryA(GMX_TEST_MODULE_PATH);
			ASSERT_NE(module_, nullptr);
			write_ = gmx::tests::FindWriter(module_);
			ASSERT_NE(write_, nullptr);

			auto installed = WriteWatchpoints::Install();
			ASSERT_TRUE(installed) << installed.error();
			watchpoints_.emplace(std::move(*installed));
		}

		void TearDown() override
		{
			watchpoints_.reset();
			if (module_)
				FreeLibrary(module_);
		}

		bool InWriter(std::uintptr_t address) const { return gmx::tests::InWriter(write_, address); }

		HMODULE module_ = nullptr;
		gmx::tests::WriteVectorFn write_ = nullptr;
		std::optional<WriteWatchpoints> watchpoints_;
	};

	struct alignas(16) Target
	{
		float before[4];
		float vector[4];
		float after[4];
	};
}

TEST_F(Watchpoints, CatchesAWriteWithTheWriterOnTheStack)
{
	Target target{};
	ASSERT_TRUE(watchpoints_->Watch(0, &target.vector[0], 4));

	write_(target.vector, 1.0f, 2.0f, 3.0f);

	auto hits = watchpoints_->TakeHits();
	ASSERT_EQ(hits.size(), 1u);
	EXPECT_EQ(hits[0].slot, 0);
	ASSERT_GE(hits[0].depth, 2u);
	EXPECT_TRUE(InWriter(hits[0].frames[0]));
	EXPECT_EQ(target.vector[0], 1.0f);
}

TEST_F(Watchpoints, ReadsAndNeighboursDontTrap)
{
	Target target{};
	ASSERT_TRUE(watchpoints_->Watch(1, &target.vector[0], 8));

	volatile float read = target.vector[0];
	(void)read;
	write_(target.before, 1.0f, 2.0f, 3.0f);
	write_(target.after, 1.0f, 2.0f, 3.0f);

	EXPECT_TRUE(watchpoints_->TakeHits().empty());
}

TEST_F(Watchpoints, EightBytesCoverBothFloats)
{
	Target target{};
	ASSERT_TRUE(watchpoints_->Watch(2, &target.vector[0], 8));

	write_(target.vector, 1.0f, 2.0f, 3.0f);
	write_(target.vector, 1.0f, 5.0f, 3.0f);

	// one hit per writing instruction
	auto hits = watchpoints_->TakeHits();
	EXPECT_GE(hits.size(), 2u);
	for (const auto& hit : hits)
		EXPECT_EQ(hit.slot, 2);
}

TEST_F(Watchpoints, ClearedSlotsStopTrapping)
{
	Target target{};
	ASSERT_TRUE(watchpoints_->Watch(3, &target.vector[0], 4));
	ASSERT_TRUE(watchpoints_->Clear(3));

	write_(target.vector, 1.0f, 2.0f, 3.0f);

	EXPECT_TRUE(watchpoints_->TakeHits().empty());
}

TEST_F(Watchpoints, RejectsBadSlotsAndAlignment)
{
	Target target{};
	EXPECT_FALSE(watchpoints_->Watch(4, &target.vector[0], 4));
	EXPECT_FALSE(watchpoints_->Watch(0, &target.vector[1], 8));
	EXPECT_FALSE(watchpoints_->Watch(0, &target.vector[0], 3));
}

TEST_F(Watchpoints, OnlyOneSetPerProcess)
{
	EXPECT_FALSE(WriteWatchpoints::Install());
}

TEST_F(Watchpoints, ClearReachesTheRegisters)
{
	Target target{};
	ASSERT_TRUE(watchpoints_->Watch(0, &target.vector[0], 4));
	write_(target.vector, 1.0f, 2.0f, 3.0f);
	ASSERT_TRUE(watchpoints_->Clear(0));

	CONTEXT context{};
	context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
	ASSERT_TRUE(GetThreadContext(GetCurrentThread(), &context));
	EXPECT_EQ(context.Dr7 & 0xFF, 0u) << std::hex << context.Dr7;
	EXPECT_EQ(context.Dr0, 0u) << std::hex << context.Dr0;
}
