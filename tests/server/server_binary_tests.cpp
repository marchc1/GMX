#include "gmx/lua/networked_vectors_patch.h"
#include "gmx/platform/windows/pe_image.h"
#include "gmx/server/collision_property_patch.h"
#include "gmx/server/constraint_sources_patch.h"
#include "gmx/server/coord_limit_patch.h"
#include "gmx/server/datadesc.h"
#include "gmx/server/explosions_patch.h"
#include "gmx/server/movement_patch.h"
#include "gmx/server/player_physics_patch.h"
#include "gmx/server/server_binary.h"
#include "gmx/server/simulation_patch.h"
#include "gmx/server/transmit_patch.h"
#include "gmx/server/weapons_patch.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <windows.h>

// Maps the game's own server.dll without running it, then finds everything the origin mirror needs

namespace
{
	class ShippedServer : public testing::Test
	{
	protected:
		void SetUp() override
		{
			auto path = std::filesystem::path(GMX_GAME_BIN_DIR) / "../../garrysmod/bin/win64/server.dll";
			if (!std::filesystem::exists(path))
				GTEST_SKIP() << path << " not found";

			module_ = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
			ASSERT_NE(module_, nullptr);
			image_ = gmx::platform::windows::ImageFromBase(module_, "server.dll");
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

TEST_F(ShippedServer, FindsEverythingTheOriginMirrorNeeds)
{
	auto binary = gmx::server::ServerBinary::Find(image_);
	ASSERT_TRUE(binary) << binary.error();

	// what GMod 2026.09.17 (10175) has as Steam updated it on 2026-12-03; a change here after an update is worth a look
	EXPECT_EQ(Rva(binary->onAddEntity), 0x3433C0u);
	EXPECT_EQ(Rva(binary->onRemoveEntity), 0x343450u);
	EXPECT_EQ(Rva(binary->gameFrame), 0x3722B0u);
	EXPECT_EQ(binary->getBaseEntitySlot, 0x28);
	EXPECT_EQ(binary->absOriginOffset, 0x33C);
	EXPECT_EQ(binary->physicsObjectOffset, 0x290);
	EXPECT_EQ(binary->moveTypeOffset, 0x1D6);
	EXPECT_EQ(binary->engineFlagsOffset, 0x190);
	EXPECT_EQ(binary->coordinateFrameOffset, 0x2EC);
	EXPECT_EQ(Rva(binary->vphysicsUpdate), 0x2F3F00u);
	EXPECT_EQ(Rva(binary->initLuaClasses), 0x13A970u);
	EXPECT_EQ(Rva(binary->luaInterfaceGlobal), 0xDA4DE8u);
}

TEST_F(ShippedServer, FindsTheEntityCoordLimit)
{
	auto sites = gmx::server::CoordLimitSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(Rva(reinterpret_cast<std::uintptr_t>(sites->maxEntityPosCoord)), 0xCB2608u);
	EXPECT_EQ(*sites->maxEntityPosCoord, gmx::server::StockMaxEntityPosCoord);
}

TEST_F(ShippedServer, ReadsDataDescFromStaticTablesToo)
{
	// m_iClassname's entry is plain data, unlike m_vecAbsOrigin's
	auto classname = gmx::server::FindDataDescOffset(image_, "m_iClassname", gmx::server::FieldType::String);
	ASSERT_TRUE(classname) << classname.error();
	EXPECT_GT(*classname, 0);
}

TEST_F(ShippedServer, DataDescChecksTheFieldType)
{
	EXPECT_FALSE(gmx::server::FindDataDescOffset(image_, "m_vecAbsOrigin", gmx::server::FieldType::Vector));
	EXPECT_FALSE(gmx::server::FindDataDescOffset(image_, "m_gmxNoSuchField", gmx::server::FieldType::Vector));
}

TEST_F(ShippedServer, FindsWhereConstraintsAreMade)
{
	auto sites = gmx::server::ConstraintSourceSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->entries.size(), 8u);
}

TEST_F(ShippedServer, FindsWhereSurroundingBoundsAreKept)
{
	auto sites = gmx::server::CollisionPropertySites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->worldSpaceSurroundingBounds - image_.base, 0x3262B0u);
}

TEST_F(ShippedServer, FindsWhereMovementRuns)
{
	auto sites = gmx::server::MovementSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->processMovement - image_.base, 0x37C550u);
	EXPECT_EQ(sites->moveOrigin, 0x98);
	EXPECT_EQ(sites->playStepSound - image_.base, 0x3012E0u);
}

TEST_F(ShippedServer, FindsHowNetworkedVarsAreSent)
{
	auto sites = gmx::lua::NetworkedVarServerSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(Rva(sites->send), 0x119ED0u);
	EXPECT_EQ(Rva(sites->writeVector), 0x3755A0u);
	EXPECT_EQ(Rva(sites->messageBuffer), 0xE6C5A0u);
}

TEST_F(ShippedServer, FindsWherePlayerPhysicsMovesThePlayer)
{
	auto sites = gmx::server::PlayerPhysicsSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->shadowUpdate - image_.base, 0x3FDA20u);
	EXPECT_EQ(sites->postThink - image_.base, 0x3F9040u);
	EXPECT_EQ(sites->physicsTarget, 0x2A50);
	EXPECT_EQ(sites->oldOrigin, 0x2628);
	EXPECT_EQ(sites->localOrigin, 0x3E4);
}

TEST_F(ShippedServer, FindsWhereWeaponsThink)
{
	auto sites = gmx::server::WeaponsSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->itemPostFrame - image_.base, 0x301070u);
	EXPECT_EQ(sites->physgunSimulate - image_.base, 0x138320u);
	EXPECT_EQ(sites->grabSimulate - image_.base, 0x6DEF80u);
	EXPECT_EQ(sites->updateObject - image_.base, 0x6DF760u);
	EXPECT_EQ(sites->playerUse - image_.base, 0x8A4A0u);
	EXPECT_EQ(sites->pickupUse - image_.base, 0x6D7D10u);
}

TEST_F(ShippedServer, FindsRadiusDamage)
{
	auto sites = gmx::server::ExplosionsSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->radiusDamage - image_.base, 0x2C4EE0u);
	EXPECT_EQ(sites->insertSound - image_.base, 0x45A1C0u);
	EXPECT_EQ(sites->worldSpaceCenter - image_.base, 0x2F42F0u);
}

TEST_F(ShippedServer, FindsTheTransmitChecks)
{
	auto sites = gmx::server::TransmitSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->checkTransmit - image_.base, 0x36F6C0u);
	EXPECT_EQ(sites->isInPvs - image_.base, 0x4510E0u);
}

TEST_F(ShippedServer, FindsWhereEntitiesSimulate)
{
	auto sites = gmx::server::SimulationSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->physicsSimulate - image_.base, 0x3D0AE0u);
	EXPECT_EQ(sites->takeDamage - image_.base, 0x2EA940u);
	EXPECT_EQ(sites->acceptInput - image_.base, 0x2D9490u);
	EXPECT_EQ(sites->enemiesOffset, 0x2548);
}
