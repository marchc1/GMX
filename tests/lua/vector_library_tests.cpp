#include "gmx/lua/matrix_library.h"
#include "gmx/lua/vector_library.h"

#include "lua/lua_harness.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>

// GMX's Vector in a real LuaJIT state from the game's lua_shared.dll: the precision rules and the layout handling

using gmx::tests::LuaHarness;
namespace lua = gmx::lua;

namespace
{
	/// Writes a Vector's floats directly, like a binary module or a stock function would
	int WriteFloats(lua::lua_State* L)
	{
		const auto& api = *lua::LoadedApi();
		auto userdata = static_cast<std::byte*>(api.touserdata(L, 1));
		float* floats;
		std::memcpy(&floats, userdata + lua::ValueOffset, sizeof(floats));
		floats[0] = static_cast<float>(api.tonumber(L, 2));
		floats[1] = static_cast<float>(api.tonumber(L, 3));
		floats[2] = static_cast<float>(api.tonumber(L, 4));
		return 0;
	}

	/// A stock Vector: 0x20 bytes, floats only
	int StockVector(lua::lua_State* L)
	{
		const auto& api = *lua::LoadedApi();
		float value[3] = {static_cast<float>(api.tonumber(L, 1)), static_cast<float>(api.tonumber(L, 2)), static_cast<float>(api.tonumber(L, 3))};
		auto userdata = static_cast<std::byte*>(api.newuserdata(L, lua::StockVectorSize));
		auto inlineValue = userdata + lua::InlineValueOffset;
		std::memcpy(userdata + lua::ValueOffset, &inlineValue, sizeof(inlineValue));
		userdata[lua::TypeOffset] = static_cast<std::byte>(lua::TypeVector);
		std::memcpy(inlineValue, value, sizeof(value));
		api.getfield(L, lua::RegistryIndex, "Vector");
		api.setmetatable(L, -2);
		return 1;
	}

	class VectorLibrary : public testing::Test
	{
	protected:
		void SetUp() override
		{
			auto harness = LuaHarness::Create();
			if (!harness)
				GTEST_SKIP() << "the game's lua_shared.dll isn't there";
			harness_.emplace(std::move(*harness));
			ASSERT_EQ(harness_->SetupError(), "");

			auto installed = lua::InstallVectorLibrary(harness_->Api(), harness_->State());
			ASSERT_TRUE(installed) << installed.error();
			auto matrices = lua::InstallMatrixLibrary(harness_->Api(), harness_->State());
			ASSERT_TRUE(matrices) << matrices.error();

			const auto& api = harness_->Api();
			api.pushcclosure(harness_->State(), &WriteFloats, 0);
			api.setfield(harness_->State(), lua::GlobalsIndex, "WriteFloats");
			api.pushcclosure(harness_->State(), &StockVector, 0);
			api.setfield(harness_->State(), lua::GlobalsIndex, "StockVector");
		}

		void Expect(const char* code)
		{
			EXPECT_EQ(harness_->Run(code), "") << code;
		}

		std::optional<LuaHarness> harness_;
	};
}

TEST_F(VectorLibrary, KeepsWhatFloatCant)
{
	Expect("local v = Vector(2^33 + 0.5, -2^33 - 0.25, 1/3) "
		   "assert(v.x - 2^33 == 0.5 and v.y + 2^33 == -0.25 and v.z == 1/3)");
	Expect("local v = Vector(2^33, 0, 0) + Vector(0.5, 0, 0) assert(v.x - 2^33 == 0.5)");
	Expect("local v = Vector(2^33, 0, 0) v:Add(Vector(0.25, 0, 0)) v.y = 2^33 + 0.125 "
		   "assert(v.x - 2^33 == 0.25 and v[2] - 2^33 == 0.125)");
	Expect("assert(Vector(2^33, 0, 0):Distance(Vector(2^33 + 1.5, 0, 0)) == 1.5)");
	Expect("assert(tostring(Vector(123456.789, 0, 0)) == '123456.789000 0.000000 0.000000')");
}

TEST_F(VectorLibrary, AdoptsFloatsWrittenWithoutIt)
{
	Expect("local v = Vector(2^33 + 0.5, 0, 0) WriteFloats(v, 1, 2, 3) assert(v.x == 1 and v.y == 2 and v.z == 3)");
	// a write that rounds to the same float isn't a write
	Expect("local v = Vector(0.1, 0, 0) WriteFloats(v, 0.1, 0, 0) assert(v.x == 0.1)");
}

TEST_F(VectorLibrary, StockSizedVectorsWorkAsFloats)
{
	Expect("local v = StockVector(1, 2, 3) assert(v.x == 1 and v:Length() == math.sqrt(14))");
	Expect("local v = StockVector(1, 2, 3) v.x = 0.1 assert(v.x == 0.1 - (0.1 - 0.10000000149011612))");
	Expect("local v = StockVector(1, 2, 3) + Vector(0.5, 0, 0) assert(v.x == 1.5)");
}

TEST_F(VectorLibrary, StockQuirks)
{
	Expect("local v = 2 / Vector(2, 4, 8) assert(v.x == 1 and v.y == 2 and v.z == 4)");
	Expect("local v = Vector(1, 2, 3) assert(v.r == 1 and v.g == 2 and v.b == 3 and v.X == 1 and v.zoo == 3)");
	Expect("local v = Vector(1, 2, 3) v.X = 9 v.foo = 9 v[1.5] = 7 assert(v.x == 7 and v.foo == nil)");
	Expect("assert(Vector('4 5') == Vector() and Vector('1 2 3') == Vector(1, 2, 3) and Vector('7') == Vector(7, 0, 0))");
	Expect("assert(Vector(1, 2, 3):WithinAABox(Vector(5, 5, 5), Vector(0, 0, 0)))");
	Expect("assert(Vector(0.0099, 0, 0):IsZero() and not Vector(0.01, 0, 0):IsZero())");
	Expect("local v = Vector(1e-20, 0, 0) v:Normalize() assert(v.x > 0 and v.x < 1e-12)");
	Expect("local v = Vector(1, 2, 3) assert(type(v.Zero) == 'function' and v.MetaName == 'Vector')");
	// stock's Mul takes a VMatrix too (2026.09.17)
	Expect("local m = Matrix() m:SetTranslation(Vector(100, 200, 300)) m:SetAngles(Angle(0, 90, 0)) "
		   "local v = Vector(1, 2, 3) v:Mul(m) assert(v == m * Vector(1, 2, 3) and math.abs(v.x - 98) < 1e-9 and math.abs(v.y - 201) < 1e-9)");
}

TEST_F(VectorLibrary, ErrorsWhereStockErrors)
{
	for (const char* code : {"local _ = Vector(1, 2, 3) + 1", "local _ = Vector(1, 2, 3) * 'x'", "Vector(1, 2, 3):Add(2)",
			 "Vector(1, 2, 3):SetUnpacked(1)", "local v = Vector() v.x = 'nine'", "local _ = Vector()[true]",
			 "Vector(1, 2, 3):Rotate()", "Vector(1, 2, 3):IsEqualTol(Vector())"})
	{
		EXPECT_NE(harness_->Run(code), "") << code;
	}
	// self is checked first, as stock does
	auto error = harness_->Run("Vector(1, 2, 3).Mul('x', {})");
	EXPECT_NE(error.find("#1"), std::string::npos) << error;
	error = harness_->Run("local m = Matrix() m.Rotate('x')");
	EXPECT_NE(error.find("#1"), std::string::npos) << error;
}

TEST_F(VectorLibrary, Rotates)
{
	Expect("local v = Vector(1, 0, 0) v:Rotate(Angle(0, 90, 0)) assert(math.abs(v.x) < 1e-12 and math.abs(v.y - 1) < 1e-12)");
}

TEST_F(VectorLibrary, DISABLED_Speed)
{
	auto time = [&](const char* code) {
		auto start = std::chrono::steady_clock::now();
		EXPECT_EQ(harness_->Run(code), "");
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	};
	std::printf("ops %.3f fields %.3f methods %.3f\n",
		time("local a, s = Vector(), Vector(0.5, 0.25, 0.125) for i = 1, 1000000 do a = a + s * 2 end"),
		time("local a, n = Vector(1, 2, 3), 0 for i = 1, 1000000 do n = n + a.x + a.y + a.z end"),
		time("local a, s = Vector(), Vector(0.5, 0.25, 0.125) for i = 1, 1000000 do a:Add(s) a:Mul(0.5) end"));
}
