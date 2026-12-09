#include "gmx/platform/windows/pe_image.h"
#include "gmx/vphysics/broadphase_patch.h"
#include "gmx/vphysics/constraint_patch.h"
#include "gmx/vphysics/constraint_solver_patch.h"
#include "gmx/vphysics/contact_point_patch.h"
#include "gmx/vphysics/creation_patch.h"
#include "gmx/vphysics/hull_patch.h"
#include "gmx/vphysics/impact_patch.h"
#include "gmx/vphysics/mindist_patch.h"
#include "gmx/vphysics/polysoup_patch.h"
#include "gmx/vphysics/shadow_patch.h"
#include "gmx/vphysics/sleep_patch.h"
#include "gmx/vphysics/vehicle_patch.h"
#include "gmx/vphysics/vphysics_binary.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <windows.h>

// Maps the game's own vphysics.dll without running it, then resolves the map against it

namespace
{
	class ShippedVPhysics : public testing::Test
	{
	protected:
		void SetUp() override
		{
			auto path = std::filesystem::path(GMX_GAME_BIN_DIR) / "vphysics.dll";
			if (!std::filesystem::exists(path))
				GTEST_SKIP() << path << " not found";

			module_ = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
			ASSERT_NE(module_, nullptr);
			image_ = gmx::platform::windows::ImageFromBase(module_, "vphysics.dll");
		}

		void TearDown() override
		{
			if (module_)
				FreeLibrary(module_);
		}

		bool InCode(const void* function) const
		{
			auto address = reinterpret_cast<const std::byte*>(function);
			return address >= image_.code.data() && address < image_.code.data() + image_.code.size();
		}

		HMODULE module_ = nullptr;
		gmx::ModuleImage image_;
	};
}

TEST_F(ShippedVPhysics, ResolvesTheDoubleInterface)
{
	auto binary = gmx::vphysics::VPhysicsBinary::Find(image_);
	ASSERT_TRUE(binary) << binary.error();

	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(binary->getObjectMatrix)));
	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(binary->beamToPosition)));
	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(binary->anglesToQuaternion)));
	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(binary->matrixToAngles)));

	// what GMod 2026.09.17 has; a change here after an update is worth a look
	EXPECT_EQ(binary->ivpObjectOffset, 0x10);
	EXPECT_EQ(binary->shadowControllerOffset, 0x20);
	EXPECT_EQ(binary->ivpFlagsOffset, 0x78);
	EXPECT_EQ(binary->enableCollisionsSlot, 0x60);
	EXPECT_EQ(binary->updateShadowSlot, 0x220);
}

TEST_F(ShippedVPhysics, LocatesTheImpactSolver)
{
	auto sites = gmx::vphysics::FastImpactSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();

	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(sites->solveImpact)));
	EXPECT_EQ(sites->psiTimeOffset, 0x108);
}

TEST_F(ShippedVPhysics, LocatesTheHullManager)
{
	auto sites = gmx::vphysics::HullPatchSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();

	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(sites->coreBeam)));
	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(sites->hullUpdate)));
}

TEST_F(ShippedVPhysics, LocatesTheSleepVerdict)
{
	auto sites = gmx::vphysics::SleepPatchSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(sites->verdict)));
}

TEST(HullPrecision, ResetsOnlyPastVanilla)
{
	using gmx::vphysics::NeedsHullReset;

	EXPECT_FALSE(NeedsHullReset(1016.0, 0.0));
	EXPECT_FALSE(NeedsHullReset(0.0, 1400.0));
	EXPECT_TRUE(NeedsHullReset(0.0, 8.5e5));
	EXPECT_TRUE(NeedsHullReset(3.4e4, 0.0));
}

TEST_F(ShippedVPhysics, FindsObjectCreation)
{
	auto sites = gmx::vphysics::CreationSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->createPolyObject - image_.base, 0x1B340u);
	EXPECT_EQ(sites->createSphereObject - image_.base, 0x1B6F0u);
}

TEST_F(ShippedVPhysics, FindsConstraintCreationAndTheFloatPositionCalls)
{
	auto sites = gmx::vphysics::ConstraintSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->ballsocket - image_.base, 0xCEA0u);
	EXPECT_EQ(sites->fixed - image_.base, 0xD060u);
	EXPECT_EQ(sites->hinge - image_.base, 0xD150u);
	EXPECT_EQ(sites->length - image_.base, 0xD240u);
	EXPECT_EQ(sites->ragdoll - image_.base, 0xD510u);
	EXPECT_EQ(sites->sliding - image_.base, 0xD600u);
	EXPECT_EQ(sites->spring - image_.base, 0x216D0u);
	EXPECT_EQ(sites->hingeAnchor - image_.base, 0x3B9A0u);
	EXPECT_EQ(sites->pulley - image_.base, 0xD420u);
	EXPECT_EQ(sites->pulleyInit - image_.base, 0x3BB30u);

	auto binary = gmx::vphysics::VPhysicsBinary::Find(image_);
	ASSERT_TRUE(binary) << binary.error();
	EXPECT_EQ(binary->gameDataOffset, 8);
	EXPECT_TRUE(InCode(reinterpret_cast<const void*>(binary->setPosition)));
}

TEST_F(ShippedVPhysics, LocatesTheConstraintSolver)
{
	auto sites = gmx::vphysics::ConstraintSolverSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->solve - image_.base, 0x3C780u);
	EXPECT_EQ(sites->bodiesOffset, 0x40);
	EXPECT_EQ(sites->bodyCountOffset, 0x3A);
	EXPECT_EQ(sites->coreOffset, 0xE8);
	EXPECT_EQ(sites->coreOriginOffset, 0xF0);
	EXPECT_EQ(sites->constraintsOffset, 0x30);
	EXPECT_EQ(sites->constraintCountOffset, 0x2A);
}

TEST_F(ShippedVPhysics, LocatesTheMindistSearches)
{
	auto sites = gmx::vphysics::MindistSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->recalc - image_.base, 0x95AD0u);
	EXPECT_EQ(sites->recalcExact - image_.base, 0x95CB0u);
	EXPECT_EQ(sites->getCacheObject - image_.base, 0x94680u);
}

TEST_F(ShippedVPhysics, LocatesThePolysoupMaterialSearch)
{
	auto sites = gmx::vphysics::PolysoupSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->search - image_.base, 0x9C1Du);
}

TEST_F(ShippedVPhysics, LocatesTheShadowControllerUpdate)
{
	auto sites = gmx::vphysics::ShadowSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->update - image_.base, 0x208E0u);
	EXPECT_EQ(sites->playerUpdate - image_.base, 0x20640u);
	EXPECT_EQ(sites->toGroundSpace - image_.base, 0x708A0u);
}

TEST_F(ShippedVPhysics, FindsTheBroadphase)
{
	auto sites = gmx::vphysics::BroadphaseSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->insert - image_.base, 0x9ECB0u);
	EXPECT_EQ(sites->optimalBox - image_.base, 0x9DF30u);
	EXPECT_EQ(sites->collect - image_.base, 0x9E3D0u);
	EXPECT_EQ(sites->collectSubbox - image_.base, 0x9E630u);
	EXPECT_EQ(sites->growVector - image_.base, 0x72BA0u);
	EXPECT_EQ(sites->elementDestructor - image_.base, 0x9DAE0u);
}

TEST_F(ShippedVPhysics, FindsTheVehicleControllers)
{
	auto sites = gmx::vphysics::VehicleSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->forceSimulate - image_.base, 0x922D0u);
	EXPECT_EQ(sites->airboatSimulate - image_.base, 0x7960u);
}

TEST_F(ShippedVPhysics, FindsTheContactPoint)
{
	auto sites = gmx::vphysics::ContactPointSites::Locate(image_);
	ASSERT_TRUE(sites) << sites.error();
	EXPECT_EQ(sites->getContactPoint - image_.base, 0x13550u);
}
