#include "gmx/client/client_binary.h"
#include "gmx/client/client_frame_patch.h"
#include "gmx/lua/networked_vectors_patch.h"
#include "gmx/platform/windows/pe_image.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <windows.h>

// Maps the game's own client.dll without running it, then finds what GMX uses in it

namespace
{
	class ShippedClient : public testing::Test
	{
	protected:
		void SetUp() override
		{
			auto path = std::filesystem::path(GMX_CLIENT_GAME_BIN_DIR) / "client.dll";
			if (!std::filesystem::exists(path))
				GTEST_SKIP() << path << " not found";

			module_ = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
			ASSERT_NE(module_, nullptr);
			image_ = gmx::platform::windows::ImageFromBase(module_, "client.dll");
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

TEST_F(ShippedClient, FindsHowNetworkedVarsAreRead)
{
	auto sites = gmx::lua::NetworkedVarClientSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(Rva(sites->handler), 0x9F580u);
	EXPECT_EQ(Rva(sites->readVector), 0x524C70u);
	EXPECT_EQ(Rva(sites->pushVector), 0x14F880u);
}

TEST_F(ShippedClient, FindsTheEntityLayout)
{
	auto binary = gmx::client::ClientBinary::Find(image_);
	ASSERT_TRUE(binary) << binary.error();
	EXPECT_EQ(Rva(binary->frameStageNotify), 0x206C20u);
	EXPECT_EQ(Rva(binary->levelInitPreEntity), 0x2085D0u);
	EXPECT_EQ(Rva(binary->setLocalOrigin), 0x1BAF20u);
	EXPECT_EQ(Rva(binary->getLocalPlayer), 0x1C8B10u);
	EXPECT_EQ(binary->localOrigin, 0x34C);
	EXPECT_EQ(binary->absOrigin, 0x31C);
	EXPECT_EQ(binary->moveParent, 0x20C);
	EXPECT_EQ(binary->renderOriginSet, 0x980);
	EXPECT_EQ(binary->renderOrigin, 0x984);
	EXPECT_EQ(binary->originalData, 0x728);
	EXPECT_EQ(Rva(binary->initLuaClasses), 0xAB300u);
	EXPECT_EQ(Rva(binary->coordinateLimit), 0x87AF78u);
	EXPECT_EQ(binary->intermediateData, 0x458);
	EXPECT_EQ(Rva(reinterpret_cast<std::uintptr_t>(binary->vectorHistoryVTable)), 0x6983E0u);
}

namespace
{
	using gmx::math::Vector3d;
	using Map = std::optional<std::pair<Vector3d, Vector3d>>;
	const Map Flatgrass = std::pair{Vector3d{-16384, -16384, -16384}, Vector3d{16384, 16384, 16384}};
}

TEST(ClientFrame, StaysAtTheOriginNearTheMap)
{
	EXPECT_EQ(gmx::client::FrameFor({100, 200, 300}, {}, Flatgrass), Vector3d{});
	EXPECT_EQ(gmx::client::FrameFor({16384 + 8000, 0, 0}, {}, Flatgrass), Vector3d{});
}

TEST(ClientFrame, FollowsAFarPlayerInSteps)
{
	Vector3d player{8589934592.0 + 777, -4294967296.0 + 333, 3000};
	auto frame = gmx::client::FrameFor(player, {}, Flatgrass);
	Vector3d expected{8589934592.0, -4294967296.0, 4096};
	EXPECT_EQ(frame, expected);
	// a step's walk doesn't move it
	auto walked = gmx::client::FrameFor(player + Vector3d{5000, 0, 0}, frame, Flatgrass);
	EXPECT_EQ(walked, frame);
	// past its reach it moves to the player
	auto moved = gmx::client::FrameFor(player + Vector3d{9000, 0, 0}, frame, Flatgrass);
	Vector3d next{8589934592.0 + 8192, -4294967296.0, 4096};
	EXPECT_EQ(moved, next);
}

TEST(ClientFrame, ComesBackToTheOriginFurtherIn)
{
	Vector3d frame{16384 + 8192 + 4096, 0, 0};
	auto outside = gmx::client::FrameFor({16384 + 7000, 0, 0}, frame, Flatgrass);
	EXPECT_EQ(outside, frame);
	auto inside = gmx::client::FrameFor({16384 + 5000, 0, 0}, frame, Flatgrass);
	EXPECT_EQ(inside, Vector3d{});
}

TEST(ClientFrame, WaitsForTheMap)
{
	EXPECT_EQ(gmx::client::FrameFor({1e9, 0, 0}, {}, std::nullopt), Vector3d{});
}
