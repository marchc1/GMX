#include "gmx/math/transform.h"
#include "math_test_helpers.h"

// Source conventions, checked by hand: x forward, y left, z up, positive pitch looks down

using namespace math_test;

TEST(MathConventions, YawTurnsLeft)
{
	ExpectNear(AngleVectors({0.0f, 90.0f, 0.0f}), {0.0, 1.0, 0.0}, 1e-15);
}

TEST(MathConventions, PositivePitchLooksDown)
{
	ExpectNear(AngleVectors({90.0f, 0.0f, 0.0f}), {0.0, 0.0, -1.0}, 1e-15);
}

TEST(MathConventions, IdentityBasis)
{
	Basis basis = AngleBasis({});
	ExpectNear(basis.forward, {1.0, 0.0, 0.0}, 0.0);
	ExpectNear(basis.right, {0.0, -1.0, 0.0}, 0.0);
	ExpectNear(basis.up, {0.0, 0.0, 1.0}, 0.0);
}

TEST(MathConventions, MatrixColumnsAreForwardLeftUp)
{
	Angle angles{20.0f, 50.0f, 10.0f};
	Basis basis = AngleBasis(angles);
	Matrix3x4d m = AngleMatrix(angles);

	ExpectNear(m.Column(0), basis.forward, 1e-15);
	ExpectNear(m.Column(1), -basis.right, 1e-15);
	ExpectNear(m.Column(2), basis.up, 1e-15);
}

TEST(MathConventions, VerticalForward)
{
	EXPECT_EQ(VectorAngles({0.0, 0.0, 1.0}), (Angle{270.0f, 0.0f, 0.0f}));
	EXPECT_EQ(VectorAngles({0.0, 0.0, -1.0}), (Angle{90.0f, 0.0f, 0.0f}));
}

TEST(MathConventions, VectorAnglesRange)
{
	Angle angles = VectorAngles({-1.0, -1.0, 1.0});
	EXPECT_GE(angles.pitch, 0.0f);
	EXPECT_LT(angles.pitch, 360.0f);
	EXPECT_GE(angles.yaw, 0.0f);
	EXPECT_LT(angles.yaw, 360.0f);
	EXPECT_NEAR(angles.yaw, 225.0f, 1e-4);
}

TEST(MathConventions, InvertUndoesTransform)
{
	Matrix3x4d m = AngleMatrix({10.0f, 20.0f, 30.0f}, {100.0, -50.0, 25.0});
	Matrix3x4d identity = ConcatTransforms(m, MatrixInvert(m));

	for (int row = 0; row < 3; ++row)
		for (int column = 0; column < 4; ++column)
			EXPECT_NEAR(identity.m[row][column], Matrix3x4d::Identity().m[row][column], 1e-12);
}

TEST(MathConventions, ConcatAppliesRightFirst)
{
	Matrix3x4d parent = AngleMatrix({0.0f, 90.0f, 0.0f}, {10.0, 0.0, 0.0});
	Matrix3x4d child = AngleMatrix({}, {1.0, 0.0, 0.0});

	// child origin is 1 forward in parent space, parent faces +y from (10, 0, 0)
	ExpectNear(ConcatTransforms(parent, child).Origin(), {10.0, 1.0, 0.0}, 1e-12);
}

TEST(MathConventions, ConcatMatchesScalarFormula)
{
	Random random;
	for (int i = 0; i < 500; ++i)
	{
		Matrix3x4d a = AngleMatrix(random.NormalAngle(), Vector3d(random.Vector(1e9f)));
		Matrix3x4d b = AngleMatrix(random.NormalAngle(), Vector3d(random.Vector(1e9f)));

		Matrix3x4d expected;
		for (int row = 0; row < 3; ++row)
		{
			for (int column = 0; column < 4; ++column)
				expected.m[row][column] = a.m[row][0] * b.m[0][column] + a.m[row][1] * b.m[1][column] + a.m[row][2] * b.m[2][column];
			expected.m[row][3] += a.m[row][3];
		}

		EXPECT_EQ(ConcatTransforms(a, b), expected);
	}
}

TEST(MathVector, Basics)
{
	Vector3d a{1.0, 2.0, 3.0};
	Vector3d b{-4.0, 5.0, 0.5};

	EXPECT_EQ(a + b, (Vector3d{-3.0, 7.0, 3.5}));
	EXPECT_EQ(a - b, (Vector3d{5.0, -3.0, 2.5}));
	EXPECT_EQ(a * 2.0, (Vector3d{2.0, 4.0, 6.0}));
	EXPECT_EQ(2.0 * a, a * 2.0);
	EXPECT_EQ(Dot(a, b), 7.5);
	EXPECT_EQ(Cross({1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}), (Vector3d{0.0, 0.0, 1.0}));
	EXPECT_EQ(a[0], 1.0);
	EXPECT_EQ(a[2], 3.0);
	EXPECT_DOUBLE_EQ(Length({3.0, 4.0, 12.0}), 13.0);
	EXPECT_EQ(Lerp(a, b, 0.5), (Vector3d{-1.5, 3.5, 1.75}));
}

TEST(MathVector, FloatRoundTrip)
{
	Vector3f f{1.5f, -2.25f, 1e7f};
	EXPECT_EQ(Vector3d(f).ToFloat(), f);
}
