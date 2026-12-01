#include "gmx/engine/bsp_header.h"
#include "gmx/engine/client_view_patch.h"
#include "gmx/engine/level_switch_patch.h"
#include "gmx/engine/partition_binary.h"
#include "gmx/engine/pvs_patch.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/platform/windows/pe_image.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <initializer_list>
#include <vector>
#include <windows.h>

// Maps the game's own engine.dll without running it, then finds the spatial partition in it

namespace
{
	class ShippedEngine : public testing::Test
	{
	protected:
		void SetUp() override
		{
			auto path = std::filesystem::path(GMX_GAME_BIN_DIR) / "engine.dll";
			if (!std::filesystem::exists(path))
				GTEST_SKIP() << path << " not found";

			module_ = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
			ASSERT_NE(module_, nullptr);
			image_ = gmx::platform::windows::ImageFromBase(module_, "engine.dll");
		}

		void TearDown() override
		{
			if (module_)
				FreeLibrary(module_);
		}

		std::uintptr_t Rva(std::uintptr_t address) const { return address - image_.base; }

		HMODULE module_ = nullptr;
		gmx::ModuleImage image_;
	};
}

TEST_F(ShippedEngine, FindsTheSpatialPartition)
{
	auto binary = gmx::engine::PartitionBinary::Find(image_);
	ASSERT_TRUE(binary) << binary.error();

	// what GMod 2026.09.17 has; a change here after an update is worth a look
	EXPECT_EQ(Rva(binary->createHandleInserted), 0x219590u);
	EXPECT_EQ(Rva(binary->insert), 0x21BEA0u);
	EXPECT_EQ(Rva(binary->enumerateInBox), 0x21AED0u);
	EXPECT_EQ(Rva(binary->enumerateAlongRay), 0x219A40u);
	EXPECT_EQ(Rva(binary->init), 0x21BBA0u);

	EXPECT_EQ(binary->clientLists, 0x1ACu);
	EXPECT_EQ(Rva(binary->mdlCacheGlobal), 0xDB92E8u);
	EXPECT_EQ(binary->mdlBeginLockSlot, 0xD0);
	EXPECT_EQ(binary->mdlEndLockSlot, 0xD8);
	EXPECT_EQ(binary->rayExtentsOffset, 0x30);
	EXPECT_EQ(binary->rayIsSweptOffset, 0x41);
}

TEST_F(ShippedEngine, FindsThePvsChecks)
{
	auto sites = gmx::engine::PvsSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->originInPvs - image_.base, 0x173D10u);
	EXPECT_EQ(sites->boxInPvs - image_.base, 0x173D80u);
	EXPECT_EQ(sites->recipients - image_.base, 0x165590u);
}

TEST_F(ShippedEngine, FindsTheTraceClipAndWorldTrace)
{
	auto sites = gmx::engine::TraceSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_NE(sites->clipRayToCollideable, 0u);
	EXPECT_NE(sites->boxTrace, 0u);
	EXPECT_NE(sites->clearTrace, 0u);
}

TEST_F(ShippedEngine, FindsTheClientView)
{
	auto sites = gmx::engine::ClientViewSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(Rva(sites->pointLeaf), 0x1884B0u);
	EXPECT_EQ(Rva(sites->leavesInBox), 0xEFE90u);
	EXPECT_EQ(Rva(sites->leavesInSphere), 0xEFFD0u);
	EXPECT_EQ(Rva(sites->leavesAlongRay), 0xF0060u);
	EXPECT_EQ(Rva(sites->buildWorldLists), 0xEADE0u);
	EXPECT_EQ(Rva(sites->drawWorldLists), 0xEBF20u);
	EXPECT_EQ(Rva(sites->skyboxVisible), 0x7F690u);
	EXPECT_EQ(sites->skyVisible, 0x588);
	EXPECT_EQ(Rva(sites->drawSkyBox), 0x101470u);
}

TEST_F(ShippedEngine, FindsWhereLevelsStart)
{
	auto sites = gmx::engine::LevelSwitchSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(Rva(sites->spawnServer), 0x166EA0u);
	EXPECT_EQ(Rva(sites->clients), 0x81D9B8u);
	EXPECT_EQ(Rva(sites->clientCount), 0x81D9C8u);
	EXPECT_EQ(Rva(sites->stringCmdVTable), 0x39F848u);
	EXPECT_EQ(sites->netChannelOffset, 0x198);
	EXPECT_EQ(sites->clientInterfaceOffset, 0x8);
	EXPECT_EQ(sites->sendNetMsgOffset, 0xF0);
}

TEST(BspHeader, TellsGmxMapsFromStockOnes)
{
	using gmx::engine::MapFormat;
	auto format = [](std::initializer_list<unsigned char> bytes) {
		std::vector<std::byte> start;
		for (auto b : bytes)
			start.push_back(static_cast<std::byte>(b));
		return gmx::engine::MapFormatOf(start);
	};
	EXPECT_EQ(format({'V', 'B', 'S', 'P', 21, 0, 0, 0}), MapFormat::Stock);
	EXPECT_EQ(format({'V', 'B', 'S', 'P', 'G', 'M', 'X', 0}), MapFormat::Gmx);
	EXPECT_EQ(format({'V', 'B', 'S', 'P', 'G', 'M', 'X', 1}), MapFormat::Stock);
	EXPECT_EQ(format({'P', 'S', 'B', 'V', 'G', 'M', 'X', 0}), MapFormat::NotBsp);
	EXPECT_EQ(format({'V', 'B', 'S', 'P'}), MapFormat::NotBsp);
}
