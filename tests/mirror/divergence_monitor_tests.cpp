#include "gmx/mirror/divergence_monitor.h"
#include "gmx/mirror/divergence_report.h"
#include "gmx/mirror/shadow_table.h"
#include "gmx/platform/module.h"

#include "fixtures/test_module_writer.h"

#include <gtest/gtest.h>

#include <windows.h>

// The adopt-on-divergence harness: a "game" module writes floats GMX shadows,
// and the monitor has to notice, adopt and name the writer

using gmx::math::Vector3d;
using gmx::math::Vector3f;
namespace mirror = gmx::mirror;

namespace
{
	const mirror::Field Origin{"m_vecAbsOrigin"};

	// float can't hold it
	constexpr double Far = 1073741824.25;

	struct FakeEntity
	{
		std::byte header[0x3C]{};
		Vector3f origin;
	};
	static_assert(offsetof(FakeEntity, origin) % 8 == 4);

	struct AlignedFakeEntity
	{
		std::byte header[0x40]{};
		Vector3f origin;
	};
	static_assert(offsetof(AlignedFakeEntity, origin) % 8 == 0);

	class Monitor : public testing::Test
	{
	protected:
		void SetUp() override
		{
			module_ = LoadLibraryA(GMX_TEST_MODULE_PATH);
			ASSERT_NE(module_, nullptr);
			write_ = gmx::tests::FindWriter(module_);
			ASSERT_NE(write_, nullptr);
		}

		void TearDown() override
		{
			monitor_.reset();
			if (module_)
				FreeLibrary(module_);
		}

		void Start(bool sampling)
		{
			std::optional<gmx::platform::WriteWatchpoints> watchpoints;
			if (sampling)
			{
				auto installed = gmx::platform::WriteWatchpoints::Install();
				ASSERT_TRUE(installed) << installed.error();
				watchpoints.emplace(std::move(*installed));
			}

			// the test exe plays GMX: its writes are converted ones
			auto own = gmx::platform::ModuleContaining(reinterpret_cast<const void*>(&Far));
			ASSERT_TRUE(own);

			mirror::DivergenceMonitor::Options options{
				.classOf = [this](const void* owner) { return owner == &aligned_ ? "AlignedFakeEntity" : "FakeEntity"; },
				.ignoredCode = own->code,
				.watchFrames = 2,
				.onNewWriter = [this](const mirror::WriterSite&) { ++newWriters_; },
			};
			monitor_.emplace(table_, std::move(watchpoints), std::move(options));
		}

		void Track(FakeEntity& entity) { table_.Track(&entity.origin, Origin, &entity); }

		void GameWrites(Vector3f& vector, float x) { write_(&vector.x, x, x, x); }

		bool InWriter(std::uintptr_t address) const { return gmx::tests::InWriter(write_, address); }

		HMODULE module_ = nullptr;
		gmx::tests::WriteVectorFn write_ = nullptr;
		mirror::ShadowTable table_;
		std::optional<mirror::DivergenceMonitor> monitor_;
		FakeEntity entity_;
		AlignedFakeEntity aligned_;
		int newWriters_ = 0;
	};
}

TEST_F(Monitor, ConvertedWritesArentDivergences)
{
	Start(true);
	Track(entity_);

	table_.Write(&entity_.origin, {Far, Far, Far});
	monitor_->EndFrame();
	table_.Write(&entity_.origin, {-Far, Far, 1.0});
	monitor_->EndFrame();

	EXPECT_EQ(monitor_->Divergences().Total(), 0u);
	EXPECT_EQ(monitor_->Writers().Total(), 0u);
	EXPECT_EQ(table_.Read(&entity_.origin), (Vector3d{-Far, Far, 1.0}));
}

TEST_F(Monitor, AdoptsAndCountsAGameWrite)
{
	Start(false);
	Track(entity_);
	table_.Write(&entity_.origin, {Far, Far, Far});

	GameWrites(entity_.origin, 7.0f);
	monitor_->EndFrame();

	EXPECT_EQ(table_.Read(&entity_.origin), (Vector3d{7.0, 7.0, 7.0}));
	EXPECT_EQ(monitor_->Divergences().Count({&Origin, "FakeEntity"}), 1u);
	EXPECT_FALSE(monitor_->Sampling());
}

TEST_F(Monitor, NamesTheGameCodeThatWrites)
{
	Start(true);
	Track(entity_);

	// first write gets it noticed and watched, the next one gets caught
	GameWrites(entity_.origin, 1.0f);
	monitor_->EndFrame();
	GameWrites(entity_.origin, 2.0f);
	monitor_->EndFrame();

	auto writers = monitor_->Writers().Ranked(10);
	ASSERT_EQ(writers.size(), 1u) << "caught " << monitor_->Writers().Total();
	const auto& [site, count] = writers.front();
	EXPECT_EQ(site.field, &Origin);
	EXPECT_EQ(site.ownerClass, "FakeEntity");
	EXPECT_TRUE(InWriter(site.frames[0]));
	EXPECT_GE(count, 1u);
	EXPECT_EQ(newWriters_, 1);

	EXPECT_NE(mirror::DescribeWriter(site).find("gmx_test_module.dll"), std::string::npos) << mirror::DescribeWriter(site);
	EXPECT_EQ(table_.Read(&entity_.origin), (Vector3d{2.0, 2.0, 2.0}));
}

TEST_F(Monitor, WatchesEightByteAlignedVectorsToo)
{
	Start(true);
	table_.Track(&aligned_.origin, Origin, &aligned_);

	GameWrites(aligned_.origin, 1.0f);
	monitor_->EndFrame();
	write_(&aligned_.origin.x, 1.0f, 1.0f, 9.0f);
	monitor_->EndFrame();

	EXPECT_GE(monitor_->Writers().Total(), 1u);
	EXPECT_EQ(monitor_->Writers().Ranked(1).front().first.ownerClass, "AlignedFakeEntity");
}

TEST_F(Monitor, ForgottenOwnersStopBeingWatched)
{
	Start(true);
	Track(entity_);

	GameWrites(entity_.origin, 1.0f);
	monitor_->EndFrame();
	monitor_->ForgetOwner(&entity_);
	GameWrites(entity_.origin, 2.0f);
	monitor_->EndFrame();

	EXPECT_EQ(monitor_->Writers().Total(), 0u);
	EXPECT_EQ(table_.Size(), 0u);
}

TEST_F(Monitor, WatchesExpireWhenNothingWrites)
{
	Start(true);
	FakeEntity others[3];
	for (auto& other : others)
		Track(other);

	for (auto& other : others)
		GameWrites(other.origin, 1.0f);
	monitor_->EndFrame();

	// two of three get watched; after watchFrames quiet frames the slots are free for the third
	monitor_->EndFrame();
	monitor_->EndFrame();
	for (auto& other : others)
		GameWrites(other.origin, 2.0f);
	monitor_->EndFrame();
	for (auto& other : others)
		GameWrites(other.origin, 3.0f);
	monitor_->EndFrame();

	EXPECT_GE(monitor_->Writers().Total(), 2u);
	EXPECT_EQ(monitor_->Divergences().Count({&Origin, "FakeEntity"}), 9u);
}
