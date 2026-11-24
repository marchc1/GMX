#include "gmx/math/transform.h"
#include "math_test_helpers.h"
#include "sdk_reference.h"

#include <cfloat>

// Far from the origin: what float loses, double has to keep

using namespace math_test;

namespace
{
	/// A few double ulps at that distance
	double DoubleTolerance(double distance)
	{
		return std::max(1e-12, distance * 8.0 * DBL_EPSILON);
	}

	class FarOrigin : public testing::TestWithParam<double>
	{
	protected:
		Vector3d Origin() const { return {GetParam(), -GetParam(), GetParam() * 0.5}; }
	};
}

TEST_P(FarOrigin, TransformRoundTrip)
{
	Random random;
	for (int i = 0; i < 500; ++i)
	{
		Matrix3x4d m = AngleMatrix(random.NormalAngle(), Origin());
		Vector3d local(random.Vector(100.0f));

		Vector3d back = VectorITransform(VectorTransform(local, m), m);
		ExpectNear(back, local, DoubleTolerance(GetParam()));
	}
}

TEST_P(FarOrigin, ParentChildRoundTrip)
{
	Random random;
	for (int i = 0; i < 500; ++i)
	{
		Matrix3x4d parent = AngleMatrix(random.NormalAngle(), Origin());
		Matrix3x4d child = AngleMatrix(random.NormalAngle(), Vector3d(random.Vector(100.0f)));

		Matrix3x4d world = ConcatTransforms(parent, child);
		Matrix3x4d back = ConcatTransforms(MatrixInvert(parent), world);

		ExpectNear(back.Origin(), child.Origin(), DoubleTolerance(GetParam()));
	}
}

TEST_P(FarOrigin, SmallOffsetsSurvive)
{
	Vector3d a = Origin();
	Vector3d b = a + Vector3d{0.25, 0.0, 0.0};

	EXPECT_NEAR(Distance(a, b), 0.25, DoubleTolerance(GetParam()));
}

INSTANTIATE_TEST_SUITE_P(Distances, FarOrigin, testing::Values(1e4, 1e7, 1e9, 1e12),
	[](const testing::TestParamInfo<double>& info) { return "1e" + std::to_string(static_cast<int>(std::log10(info.param))); });

TEST(MathPrecision, FloatLosesItFarOut)
{
	// The reason for all of this: at 1e9 a float can't hold a 100 unit local offset to within a unit
	Random random;
	double worst = 0.0;
	for (int i = 0; i < 200; ++i)
	{
		Vector3f origin{1e9f, -1e9f, 5e8f};
		Matrix3x4f m = sdk::AngleMatrix(random.NormalAngle(), origin);
		Vector3f local = random.Vector(100.0f);

		Vector3f back = sdk::VectorITransform(sdk::VectorTransform(local, m), m);
		worst = std::max(worst, Length(Vector3d(back) - Vector3d(local)));
	}

	EXPECT_GT(worst, 1.0);
}
