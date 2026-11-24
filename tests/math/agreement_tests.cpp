#include "gmx/math/transform.h"
#include "math_test_helpers.h"
#include "sdk_reference.h"

// Where float was already good enough, GMX must give the SDK's answer

using namespace math_test;

namespace
{
	constexpr int Cases = 2000;
}

TEST(MathAgreement, AngleVectors)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Angle angles = random.NormalAngle();
		auto reference = sdk::AngleVectors(angles);
		auto basis = AngleBasis(angles);

		ExpectNearFloat(basis.forward, reference.forward);
		ExpectNearFloat(basis.right, reference.right);
		ExpectNearFloat(basis.up, reference.up);
		ExpectNearFloat(AngleVectors(angles), reference.forward);
	}
}

TEST(MathAgreement, VectorAngles)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Vector3f forward = random.Vector(1000.0f);
		ExpectSameAngle(VectorAngles(Vector3d(forward)), sdk::VectorAngles(forward));
	}
}

TEST(MathAgreement, AngleMatrix)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Angle angles = random.NormalAngle();
		Vector3f origin = random.Vector(1000.0f);
		ExpectNearFloat(AngleMatrix(angles, Vector3d(origin)), sdk::AngleMatrix(angles, origin));
	}
}

TEST(MathAgreement, MatrixAngles)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Matrix3x4f matrix = sdk::AngleMatrix(random.NormalAngle(), random.Vector(1000.0f));
		ExpectSameAngle(MatrixAngles(Matrix3x4d::FromFloat(matrix)), sdk::MatrixAngles(matrix));
	}
}

TEST(MathAgreement, ConcatTransforms)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Matrix3x4f a = sdk::AngleMatrix(random.NormalAngle(), random.Vector(1000.0f));
		Matrix3x4f b = sdk::AngleMatrix(random.NormalAngle(), random.Vector(1000.0f));
		ExpectNearFloat(ConcatTransforms(Matrix3x4d::FromFloat(a), Matrix3x4d::FromFloat(b)), sdk::ConcatTransforms(a, b), 1000.0);
	}
}

TEST(MathAgreement, MatrixInvert)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Matrix3x4f matrix = sdk::AngleMatrix(random.NormalAngle(), random.Vector(1000.0f));
		ExpectNearFloat(MatrixInvert(Matrix3x4d::FromFloat(matrix)), sdk::MatrixInvert(matrix), 1000.0);
	}
}

TEST(MathAgreement, Transforms)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Matrix3x4f matrix = sdk::AngleMatrix(random.NormalAngle(), random.Vector(1000.0f));
		Matrix3x4d doubleMatrix = Matrix3x4d::FromFloat(matrix);
		Vector3f v = random.Vector(1000.0f);

		ExpectNearFloat(VectorTransform(Vector3d(v), doubleMatrix), sdk::VectorTransform(v, matrix), 1000.0);
		ExpectNearFloat(VectorITransform(Vector3d(v), doubleMatrix), sdk::VectorITransform(v, matrix), 1000.0);
		ExpectNearFloat(VectorRotate(Vector3d(v), doubleMatrix), sdk::VectorRotate(v, matrix), 1000.0);
		ExpectNearFloat(VectorIRotate(Vector3d(v), doubleMatrix), sdk::VectorIRotate(v, matrix), 1000.0);
	}
}

TEST(MathAgreement, Normalize)
{
	Random random;
	for (int i = 0; i < Cases; ++i)
	{
		Vector3f v = random.Vector(1000.0f);
		Vector3d d(v);

		float referenceLength = sdk::VectorNormalize(v);
		double length = Normalize(d);

		EXPECT_NEAR(length, referenceLength, FloatTolerance(referenceLength));
		ExpectNearFloat(d, v);
	}
}

TEST(MathAgreement, NormalizeZero)
{
	Vector3f v;
	Vector3d d;

	EXPECT_EQ(sdk::VectorNormalize(v), 0.0f);
	EXPECT_EQ(Normalize(d), 0.0);
	ExpectNearFloat(d, v);
}

TEST(MathAgreement, GimbalLock)
{
	for (float pitch : {90.0f, -90.0f})
	{
		for (float yaw : {0.0f, 30.0f, -120.0f})
		{
			Angle angles{pitch, yaw, 0.0f};
			Matrix3x4f matrix = sdk::AngleMatrix(angles, {});
			ExpectSameAngle(MatrixAngles(Matrix3x4d::FromFloat(matrix)), sdk::MatrixAngles(matrix), 0.01);
		}
	}
}

TEST(MathAgreement, VerticalVectorAngles)
{
	for (Vector3f forward : {Vector3f{0, 0, 1}, Vector3f{0, 0, -1}, Vector3f{0, 0, 0}})
		ExpectSameAngle(VectorAngles(Vector3d(forward)), sdk::VectorAngles(forward), 0.0);
}
