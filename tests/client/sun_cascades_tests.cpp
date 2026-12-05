#include "gmx/client/sun_cascades.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>

namespace
{
	using gmx::math::Vector3d;

	std::array<double, 4> Transform(const std::array<float, 16>& m, const Vector3d& p)
	{
		std::array<double, 4> out{};
		for (std::size_t r = 0; r < 4; ++r)
			out[r] = m[r * 4 + 0] * p.x + m[r * 4 + 1] * p.y + m[r * 4 + 2] * p.z + m[r * 4 + 3];
		return out;
	}

	/// What gmx_sun_fxc.h works out for a point in the frame in a cascade: its place across the cascade, -0.5 to 0.5, and
	/// its depth, 0 to 1
	std::array<double, 3> ShaderLookup(const float (&c)[gmx::client::SunRegisters][4], int cascade, const Vector3d& p)
	{
		auto light = [&](int r) { return c[r][0] * p.x + c[r][1] * p.y + c[r][2] * p.z + c[r][3]; };
		double x = light(0), y = light(1), z = light(2);
		const auto& square = c[3 + cascade];
		const auto& depths = c[7 + cascade];
		return {(x - square[0]) * square[2], (y - square[1]) * square[2], (z - depths[0]) * depths[1]};
	}
}

TEST(SunCascades, BasisIsOrthonormal)
{
	for (auto travel : {Vector3d{0.23, -0.44, -0.87}, Vector3d{0.0, 0.0, -1.0}, Vector3d{1.0, 0.0, -0.1}})
	{
		auto basis = gmx::client::SunBasis::Of(travel);
		EXPECT_NEAR(gmx::math::Length(basis.right), 1.0, 1e-9);
		EXPECT_NEAR(gmx::math::Length(basis.up), 1.0, 1e-9);
		EXPECT_NEAR(gmx::math::Length(basis.travel), 1.0, 1e-9);
		EXPECT_NEAR(gmx::math::Dot(basis.right, basis.up), 0.0, 1e-9);
		EXPECT_NEAR(gmx::math::Dot(basis.right, basis.travel), 0.0, 1e-9);
		EXPECT_NEAR(gmx::math::Dot(basis.up, basis.travel), 0.0, 1e-9);
	}
}

TEST(SunCascades, MovesOnlyAStepAtATime)
{
	auto basis = gmx::client::SunBasis::Of({0.23, -0.44, -0.87});
	Vector3d eye{-3200.0, -704.0, -5936.0};
	auto cascade = gmx::client::CascadeAround(basis, 1, eye);
	double step = gmx::client::SunCascadeHalves[1] / 4.0;
	EXPECT_LE(std::abs(gmx::math::Dot(eye, basis.right) - cascade.x), step / 2.0 + 1e-9);
	EXPECT_LE(std::abs(gmx::math::Dot(eye, basis.up) - cascade.y), step / 2.0 + 1e-9);
	EXPECT_EQ(gmx::client::CascadeAround(basis, 1, eye + basis.right * (step * 0.2)), cascade);
}

TEST(SunCascades, ClipHoldsWhatTouches)
{
	auto basis = gmx::client::SunBasis::Of({0.23, -0.44, -0.87});
	Vector3d eye{-3200.0, -704.0, -5936.0};
	Vector3d frame{4096.0, -8192.0, 0.0};
	for (int i = 0; i < gmx::client::SunCascadeCount; ++i)
	{
		auto cascade = gmx::client::CascadeAround(basis, i, eye);
		auto clip = Transform(gmx::client::CascadeClip(basis, cascade, frame), eye - frame);
		EXPECT_LE(std::abs(clip[0]), 0.2);
		EXPECT_LE(std::abs(clip[1]), 0.2);
		EXPECT_GT(clip[2], 0.0);
		EXPECT_LT(clip[2], 1.0);
		EXPECT_DOUBLE_EQ(clip[3], 1.0);
		EXPECT_TRUE(gmx::client::CascadeTouches(basis, cascade, eye - Vector3d{1, 1, 1}, eye + Vector3d{1, 1, 1}));
		auto far = eye + basis.right * (cascade.half * 3.0);
		EXPECT_FALSE(gmx::client::CascadeTouches(basis, cascade, far - Vector3d{1, 1, 1}, far + Vector3d{1, 1, 1}));
	}
}

TEST(SunCascades, ShaderFindsWhereTheCascadeWasDrawn)
{
	auto basis = gmx::client::SunBasis::Of({0.23, -0.44, -0.87});
	Vector3d eye{-3200.0, -704.0, -5936.0};
	Vector3d frame{4096.0, -8192.0, 0.0};
	std::array<std::optional<gmx::client::SunCascade>, gmx::client::SunCascadeCount> drawn;
	for (int i = 0; i < gmx::client::SunCascadeCount; ++i)
		drawn[static_cast<std::size_t>(i)] = gmx::client::CascadeAround(basis, i, eye);
	float constants[gmx::client::SunRegisters][4];
	gmx::client::FillSunConstants(constants, basis, drawn, frame, {255.0, 255.0, 255.0});
	Vector3d point = eye + Vector3d{300.0, -200.0, -150.0} - frame;
	for (int i = 0; i < gmx::client::SunCascadeCount; ++i)
	{
		auto clip = Transform(gmx::client::CascadeClip(basis, *drawn[static_cast<std::size_t>(i)], frame), point);
		auto lookup = ShaderLookup(constants, i, point);
		// clip space is twice the shader's square, and the same depth
		EXPECT_NEAR(lookup[0] * 2.0, clip[0], 1e-3);
		EXPECT_NEAR(lookup[1] * 2.0, clip[1], 1e-3);
		EXPECT_NEAR(lookup[2], clip[2], 1e-4);
	}
	EXPECT_FLOAT_EQ(constants[gmx::client::SunColourRegister][0], 1.0f);
}

TEST(SunCascades, MissingCascadesHoldNothing)
{
	auto basis = gmx::client::SunBasis::Of({0.0, 0.0, -1.0});
	std::array<std::optional<gmx::client::SunCascade>, gmx::client::SunCascadeCount> drawn;
	drawn[2] = gmx::client::CascadeAround(basis, 2, {});
	float constants[gmx::client::SunRegisters][4];
	gmx::client::FillSunConstants(constants, basis, drawn, {}, {});
	auto lookup = ShaderLookup(constants, 0, {10.0, 10.0, 0.0});
	EXPECT_GT(std::abs(lookup[0]), 0.5);
	lookup = ShaderLookup(constants, 2, {10.0, 10.0, 0.0});
	EXPECT_LT(std::abs(lookup[0]), 0.5);
}
