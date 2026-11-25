#include "gmx/math/transform.h"
#include "gmx/vphysics/constraint_frames.h"

#include <gtest/gtest.h>

using gmx::math::Angle;
using gmx::math::Vector3d;
namespace vphysics = gmx::vphysics;
namespace math = gmx::math;

namespace
{
	constexpr double Far = 8589934592.0;
}

TEST(ConstraintFrames, RelativeIsTheAttachedFrameInReferenceSpace)
{
	auto reference = math::AngleMatrix(Angle{0, 30, 0}, {Far, 0, 0});
	auto attached = math::AngleMatrix(Angle{0, 30, 0}, math::VectorTransform({42.25, 0.5, 0}, reference));

	auto relative = vphysics::Relative(reference, attached);
	EXPECT_NEAR(relative.m[0][3], 42.25, 1e-6);
	EXPECT_NEAR(relative.m[1][3], 0.5, 1e-6);
	EXPECT_NEAR(relative.m[0][0], 1.0, 1e-12);
}

TEST(ConstraintFrames, SnapsNearlyAxisAlignedDirections)
{
	EXPECT_EQ(vphysics::SnapToAxis({0.0, -0.9995, 0.03}), (Vector3d{0, -1, 0}));
	auto loose = Vector3d{0.6, 0.8, 0.0};
	EXPECT_EQ(vphysics::SnapToAxis(loose), loose);
}

TEST(ConstraintFrames, SlideEndsAreRelativeToTheAttachedObject)
{
	auto limits = vphysics::SlideEnds({1, 0, 0}, {Far + 100, 0, 0}, {Far, 0, 0}, {Far + 40, 0, 0});
	EXPECT_EQ(limits.min, -40.0);
	EXPECT_EQ(limits.max, 60.0);

	// the attached object outside the ends widens them
	limits = vphysics::SlideEnds({1, 0, 0}, {Far, 0, 0}, {Far + 100, 0, 0}, {Far + 150, 0, 0});
	EXPECT_EQ(limits.min, -150.0);
	EXPECT_EQ(limits.max, 0.0);
}

TEST(ConstraintFrames, SlackFollowsFloat)
{
	EXPECT_LT(vphysics::FloatSlack(100.0), 0.02);
	EXPECT_GT(vphysics::FloatSlack(Far), 1024.0);
	EXPECT_TRUE(vphysics::IsFar({0, -20000, 0}));
	EXPECT_FALSE(vphysics::IsFar({16000, 0, -16000}));
}

TEST(ConstraintFrames, CloseEnoughUsesThatSlack)
{
	math::Vector3f game{100.0f, 0.0f, 0.0f};
	EXPECT_TRUE(vphysics::CloseEnough(game, Vector3d{100.001, 0, 0}, 100.0));
	EXPECT_FALSE(vphysics::CloseEnough(game, Vector3d{101, 0, 0}, 100.0));
	EXPECT_TRUE(vphysics::CloseEnough(game, Vector3d{101, 0, 0}, Far));
}
