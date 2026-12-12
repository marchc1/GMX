#include "gmx/lua/matrix_library.h"

#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace gmx::lua
{
	namespace
	{
		using math::Matrix4x4d;
		using math::Vector3d;

		// every function is a closure over the VMatrix metatable
		constexpr int Metatable = UpvalueIndex(1);

		constexpr double FloatEpsilon = 1.1920928955078125e-07;
		/// MatrixInverseGeneral's smallest pivot (the float 1e-6)
		constexpr double SmallestPivot = static_cast<double>(1e-6f);
		/// VMatrix::IsRotationMatrix's tolerance
		constexpr double RotationTolerance = static_cast<double>(0.01f);

		const Api* api_ = nullptr;

		const Api& L_()
		{
			return *api_;
		}

		MatrixRef Check(lua_State* L, int index)
		{
			auto matrix = MatrixRef::At(L_(), L, index);
			if (!matrix)
				L_().typerror(L, index, "VMatrix");
			return *matrix;
		}

		Matrix4x4d Get(lua_State* L, int index)
		{
			return Check(L, index).Get();
		}

		Vector3d VectorArg(lua_State* L, int index)
		{
			auto vector = VectorRef::At(L_(), L, index);
			if (!vector)
				L_().typerror(L, index, "Vector");
			return vector->Get();
		}

		math::Angle AngleArg(lua_State* L, int index)
		{
			auto angle = AngleAt(L_(), L, index);
			if (!angle)
				L_().typerror(L, index, "Angle");
			return *angle;
		}

		int Push(lua_State* L, const Matrix4x4d& value)
		{
			PushMatrix(L_(), L, value, Metatable);
			return 1;
		}

		int PushVector3(lua_State* L, const Vector3d& value)
		{
			const auto& api = L_();
			api.getfield(L, RegistryIndex, "Vector");
			PushVector(api, L, value, -1);
			api.remove(L, -2);
			return 1;
		}

		int PushBool(lua_State* L, bool value)
		{
			L_().pushboolean(L, value ? 1 : 0);
			return 1;
		}

		/// ILuaBase::GetTypeName's names, by GMod's type (lua_shared.dll 0x1800b2040 in 2026.09.17)
		constexpr const char* TypeNames[] = {"nil", "bool", "lightuserdata", "number", "string", "table", "function",
			"userdata", "thread", "entity", "vector", "angle", "physobj", "save", "restore", "damageinfo", "effectdata",
			"movedata", "recipientfilter", "usercmd", "vehicle", "material", "panel", "particle", "particleemitter",
			"texture", "usermsg", "convar", "mesh", "matrix", "sound", "pixelvishandle", "dlight", "video", "file",
			"locomotion", "path", "navarea", "soundhandle", "navladder", "particlesystem", "projectedtexture",
			"physcollide", "surfaceinfo"};

		/// The type name GMod's own errors give: a userdata's by its type byte
		std::string TypeName(lua_State* L, int index)
		{
			const auto& api = L_();
			int type = api.type(L, index);
			if (type == Userdata)
			{
				if (auto* userdata = api.touserdata(L, index))
					type = TypeOf(userdata);
			}
			if (type < 0 || type >= static_cast<int>(std::size(TypeNames)))
				return type < 0 ? "nil" : "userdata";
			return TypeNames[type];
		}

		/// luaL_typename's
		std::string LuaTypeName(lua_State* L, int index)
		{
			switch (L_().type(L, index))
			{
			case None: return "no value";
			case Nil: return "nil";
			case Boolean: return "boolean";
			case Number: return "number";
			case String: return "string";
			case Table: return "table";
			case Function: return "function";
			case LightUserdata:
			case Userdata: return "userdata";
			default: return "thread";
			}
		}

		/// luaL_error
		[[noreturn]] void Raise(lua_State* L, const std::string& message)
		{
			const auto& api = L_();
			api.where(L, 1);
			std::string text = api.tolstring(L, -1, nullptr);
			api.settop(L, -2);
			text += message;
			api.pushlstring(L, text.data(), text.size());
			api.error(L);
			std::abort();
		}

		double& At(Matrix4x4d& m, int i)
		{
			return m.m[i / 4][i % 4];
		}

		Matrix4x4d Multiply(const Matrix4x4d& a, const Matrix4x4d& b)
		{
			Matrix4x4d out;
			for (int row = 0; row < 4; ++row)
			{
				for (int column = 0; column < 4; ++column)
				{
					out.m[row][column] = a.m[row][0] * b.m[0][column] + a.m[row][1] * b.m[1][column] + a.m[row][2] * b.m[2][column] +
						a.m[row][3] * b.m[3][column];
				}
			}
			return out;
		}

		Vector3d Column(const Matrix4x4d& m, int column)
		{
			return {m.m[0][column], m.m[1][column], m.m[2][column]};
		}

		void SetColumn(Matrix4x4d& m, int column, const Vector3d& v)
		{
			m.m[0][column] = v.x;
			m.m[1][column] = v.y;
			m.m[2][column] = v.z;
		}

		double Magnitude(const Vector3d& v)
		{
			return std::sqrt(math::Dot(v, v));
		}

		/// VectorNormalize: divides by length + FLT_EPSILON, so zero stays zero
		Vector3d StockNormalized(const Vector3d& v)
		{
			return v * (1.0 / (Magnitude(v) + FloatEpsilon));
		}

		Vector3d ColumnLengths(const Matrix4x4d& m)
		{
			return {Magnitude(Column(m, 0)), Magnitude(Column(m, 1)), Magnitude(Column(m, 2))};
		}

		Matrix4x4d Rotation(const math::Angle& angles)
		{
			return Matrix4x4d::From3x4(math::AngleMatrix(angles));
		}

		/// MatrixInverseGeneral: Gauss-Jordan with partial pivoting over a row map. Null when no pivot is over 1e-6
		std::optional<Matrix4x4d> InverseGeneral(const Matrix4x4d& source)
		{
			double mat[4][8] = {};
			int rowMap[4];
			for (int i = 0; i < 4; ++i)
			{
				for (int j = 0; j < 4; ++j)
					mat[i][j] = source.m[i][j];
				mat[i][4 + i] = 1.0;
				rowMap[i] = i;
			}
			for (int row = 0; row < 4; ++row)
			{
				double largest = SmallestPivot;
				int largestAt = -1;
				for (int test = row; test < 4; ++test)
				{
					double value = std::abs(mat[rowMap[test]][row]);
					if (value > largest)
					{
						largestAt = test;
						largest = value;
					}
				}
				if (largestAt == -1)
					return std::nullopt;
				std::swap(rowMap[largestAt], rowMap[row]);
				double* pivot = mat[rowMap[row]];
				double scale = 1.0 / pivot[row];
				for (int j = 0; j < 8; ++j)
					pivot[j] *= scale;
				pivot[row] = 1.0;
				for (int i = 0; i < 4; ++i)
				{
					if (i == row)
						continue;
					double* other = mat[rowMap[i]];
					double factor = -other[row];
					for (int j = 0; j < 8; ++j)
						other[j] = factor * pivot[j] + other[j];
					other[row] = 0.0;
				}
			}
			Matrix4x4d out;
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
					out.m[i][j] = mat[rowMap[i]][4 + j];
			return out;
		}

		/// MatrixInverseTR: [R^T | -R^T t], the bottom row 0 0 0 1. In place it reads what it has already written,
		/// as InvertTR2 does
		void InverseTR(const Matrix4x4d& source, Matrix4x4d& out)
		{
			const auto& s = source;
			out.m[0][0] = s.m[0][0];
			out.m[0][1] = s.m[1][0];
			out.m[0][2] = s.m[2][0];
			out.m[1][0] = s.m[0][1];
			out.m[1][1] = s.m[1][1];
			out.m[1][2] = s.m[2][1];
			out.m[2][0] = s.m[0][2];
			out.m[2][1] = s.m[1][2];
			out.m[2][2] = s.m[2][2];
			Vector3d t{-s.m[0][3], -s.m[1][3], -s.m[2][3]};
			out.m[0][3] = out.m[0][1] * t.y + out.m[0][0] * t.x + out.m[0][2] * t.z;
			out.m[1][3] = out.m[1][1] * t.y + out.m[1][0] * t.x + out.m[1][2] * t.z;
			out.m[2][3] = out.m[2][1] * t.y + out.m[2][0] * t.x + out.m[2][2] * t.z;
			out.m[3][0] = 0.0;
			out.m[3][1] = 0.0;
			out.m[3][2] = 0.0;
			out.m[3][3] = 1.0;
		}

		/// Compares that pass when they're equal or NaN, like the stock checks
		bool NotFailing(double value, double expected)
		{
			return value == expected || std::isnan(value);
		}

		/// Truncates toward zero. NaN and what an int can't hold are out of range
		int Index(double value)
		{
			if (!(value > -2147483649.0 && value < 2147483648.0))
				return 0;
			return static_cast<int>(value);
		}

		int New(lua_State* L)
		{
			const auto& api = L_();
			switch (api.type(L, 1))
			{
			case None:
			case Nil:
				return Push(L, Matrix4x4d::Identity());
			case Userdata:
				if (auto copy = MatrixRef::At(api, L, 1))
					return Push(L, copy->Get());
				break;
			case Table:
			{
				Matrix4x4d value;
				for (int row = 1; row <= 4; ++row)
				{
					api.pushnumber(L, row);
					api.rawget(L, 1);
					if (api.type(L, -1) != Table)
					{
						Raise(L, "bad row (" + std::to_string(row) + ") from argument #1 of 'Matrix' (table expected, got " +
							TypeName(L, -1) + ")");
					}
					for (int column = 1; column <= 4; ++column)
					{
						api.pushnumber(L, column);
						api.rawget(L, -2);
						if (api.type(L, -1) != Number)
						{
							Raise(L, "bad element (" + std::to_string(row) + ", " + std::to_string(column) +
								") from argument #1 of 'Matrix' (number expected, got " + TypeName(L, -1) + ")");
						}
						value.m[row - 1][column - 1] = api.tonumber(L, -1);
						api.settop(L, -2);
					}
					api.settop(L, -2);
				}
				return Push(L, value);
			}
			default:
				break;
			}
			Raise(L, "bad argument #1 to 'Matrix' (table, VMatrix or nil expected, got " + TypeName(L, 1) + ")");
		}

		int Eq(lua_State* L)
		{
			auto a = Get(L, 1);
			auto b = Get(L, 2);
			return PushBool(L, std::memcmp(&a, &b, sizeof(a)) == 0);
		}

		template <int Sign>
		int AddSub(lua_State* L)
		{
			auto a = Get(L, 1);
			auto b = Get(L, 2);
			for (int i = 0; i < 16; ++i)
				At(a, i) = Sign > 0 ? At(a, i) + At(b, i) : At(a, i) - At(b, i);
			return Push(L, a);
		}

		int Unm(lua_State* L)
		{
			auto a = Get(L, 1);
			for (int i = 0; i < 16; ++i)
				At(a, i) = -At(a, i);
			return Push(L, a);
		}

		int Mul(lua_State* L)
		{
			auto a = Get(L, 1);
			if (auto vector = VectorRef::At(L_(), L, 2))
			{
				auto v = vector->Get();
				Vector3d out;
				for (int row = 0; row < 3; ++row)
				{
					out[static_cast<std::size_t>(row)] =
						(a.m[row][0] * v.x + a.m[row][1] * v.y) + (a.m[row][2] * v.z + a.m[row][3]);
				}
				return PushVector3(L, out);
			}
			if (auto b = MatrixRef::At(L_(), L, 2))
				return Push(L, Multiply(a, b->Get()));
			auto message = "Vector or Matrix expected, got " + LuaTypeName(L, 2);
			L_().argerror(L, 2, message.c_str());
			return 0;
		}

		int ToString(lua_State* L)
		{
			auto m = Get(L, 1);
			char text[256];
			std::snprintf(text, sizeof(text),
				"[%.5f,\t%.5f,\t%.5f,\t%.5f]\n[%.5f,\t%.5f,\t%.5f,\t%.5f]\n[%.5f,\t%.5f,\t%.5f,\t%.5f]\n[%.5f,\t%.5f,\t%.5f,\t%.5f]",
				m.m[0][0], m.m[0][1], m.m[0][2], m.m[0][3], m.m[1][0], m.m[1][1], m.m[1][2], m.m[1][3], m.m[2][0], m.m[2][1],
				m.m[2][2], m.m[2][3], m.m[3][0], m.m[3][1], m.m[3][2], m.m[3][3]);
			L_().pushstring(L, text);
			return 1;
		}

		template <class Op>
		int InPlace(lua_State* L, Op op)
		{
			auto self = Check(L, 1);
			auto value = self.Get();
			op(value);
			self.Set(value);
			return 0;
		}

		int AddInPlace(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto other = Get(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) {
				for (int i = 0; i < 16; ++i)
					At(m, i) += At(other, i);
			});
		}

		int SubInPlace(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto other = Get(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) {
				for (int i = 0; i < 16; ++i)
					At(m, i) -= At(other, i);
			});
		}

		int MulInPlace(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto other = Get(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) { m = Multiply(m, other); });
		}

		int Set(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto other = Get(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) { m = other; });
		}

		int ToTable(lua_State* L)
		{
			const auto& api = L_();
			auto m = Get(L, 1);
			api.createtable(L, 4, 0);
			for (int row = 0; row < 4; ++row)
			{
				api.createtable(L, 4, 0);
				for (int column = 0; column < 4; ++column)
				{
					api.pushnumber(L, m.m[row][column]);
					api.rawseti(L, -2, column + 1);
				}
				api.rawseti(L, -2, row + 1);
			}
			return 1;
		}

		int Unpack(lua_State* L)
		{
			auto m = Get(L, 1);
			for (int i = 0; i < 16; ++i)
				L_().pushnumber(L, At(m, i));
			return 16;
		}

		/// Each element is written as it's read, so an error part way leaves the ones before it
		int SetUnpacked(lua_State* L)
		{
			auto self = Check(L, 1);
			for (int i = 0; i < 16; ++i)
			{
				double element = L_().checknumber(L, i + 2);
				auto value = self.Get();
				At(value, i) = element;
				self.Set(value);
			}
			return 0;
		}

		int Identity(lua_State* L)
		{
			return InPlace(L, [](Matrix4x4d& m) { m = Matrix4x4d::Identity(); });
		}

		int Zero(lua_State* L)
		{
			return InPlace(L, [](Matrix4x4d& m) { m = Matrix4x4d{}; });
		}

		int IsIdentity(lua_State* L)
		{
			auto m = Get(L, 1);
			for (int i = 0; i < 16; ++i)
			{
				if (!NotFailing(At(m, i), i % 5 == 0 ? 1.0 : 0.0))
					return PushBool(L, false);
			}
			return PushBool(L, true);
		}

		int IsZero(lua_State* L)
		{
			auto m = Get(L, 1);
			for (int i = 0; i < 16; ++i)
			{
				if (!NotFailing(At(m, i), 0.0))
					return PushBool(L, false);
			}
			return PushBool(L, true);
		}

		/// The 3x3's rows: unit length and at right angles, within 0.01. A NaN test passes
		int IsRotationMatrix(lua_State* L)
		{
			auto m = Get(L, 1);
			Vector3d rows[3];
			for (int row = 0; row < 3; ++row)
				rows[row] = {m.m[row][0], m.m[row][1], m.m[row][2]};
			auto under = [](double value) { return !(value >= RotationTolerance); };
			bool rotation = true;
			for (const auto& row : rows)
				rotation = rotation && under(std::abs(1.0 - Magnitude(row)));
			rotation = rotation && under(std::abs(math::Dot(rows[0], rows[1]))) && under(std::abs(math::Dot(rows[0], rows[2]))) &&
				under(std::abs(math::Dot(rows[1], rows[2])));
			return PushBool(L, rotation);
		}

		int Invert(lua_State* L)
		{
			auto self = Check(L, 1);
			auto inverse = InverseGeneral(self.Get());
			if (inverse)
				self.Set(*inverse);
			return PushBool(L, inverse.has_value());
		}

		int GetInverse(lua_State* L)
		{
			if (auto inverse = InverseGeneral(Get(L, 1)))
				return Push(L, *inverse);
			return 0;
		}

		int InvertTR(lua_State* L)
		{
			return InPlace(L, [](Matrix4x4d& m) {
				Matrix4x4d inverse;
				InverseTR(m, inverse);
				m = inverse;
			});
		}

		int InvertTR2(lua_State* L)
		{
			return InPlace(L, [](Matrix4x4d& m) { InverseTR(m, m); });
		}

		int GetInverseTR(lua_State* L)
		{
			Matrix4x4d inverse;
			InverseTR(Get(L, 1), inverse);
			return Push(L, inverse);
		}

		int GetForward(lua_State* L) { return PushVector3(L, Column(Get(L, 1), 0)); }
		int GetRight(lua_State* L) { return PushVector3(L, -Column(Get(L, 1), 1)); }
		int GetUp(lua_State* L) { return PushVector3(L, Column(Get(L, 1), 2)); }
		int GetTranslation(lua_State* L) { return PushVector3(L, Column(Get(L, 1), 3)); }
		int GetScale(lua_State* L) { return PushVector3(L, ColumnLengths(Get(L, 1))); }

		template <int ColumnIndex, int Sign>
		int SetColumnFn(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto v = VectorArg(L, 2) * static_cast<double>(Sign);
			return InPlace(L, [&](Matrix4x4d& m) { SetColumn(m, ColumnIndex, v); });
		}

		int GetField(lua_State* L)
		{
			auto m = Get(L, 1);
			int row = Index(L_().checknumber(L, 2));
			int column = Index(L_().checknumber(L, 3));
			if (row < 1 || row > 4 || column < 1 || column > 4)
				return 0;
			L_().pushnumber(L, m.m[row - 1][column - 1]);
			return 1;
		}

		int SetField(lua_State* L)
		{
			auto self = Check(L, 1);
			int row = Index(L_().checknumber(L, 2));
			int column = Index(L_().checknumber(L, 3));
			double value = L_().checknumber(L, 4);
			if (row < 1 || row > 4 || column < 1 || column > 4)
				return 0;
			auto m = self.Get();
			m.m[row - 1][column - 1] = value;
			self.Set(m);
			return 0;
		}

		int Translate(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto v = VectorArg(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) {
				for (int row = 0; row < 4; ++row)
					m.m[row][3] += m.m[row][0] * v.x + m.m[row][1] * v.y + m.m[row][2] * v.z;
			});
		}

		int Rotate(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto rotation = Rotation(AngleArg(L, 2));
			return InPlace(L, [&](Matrix4x4d& m) { m = Multiply(m, rotation); });
		}

		int Scale(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto v = VectorArg(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) {
				for (int row = 0; row < 4; ++row)
				{
					m.m[row][0] *= v.x;
					m.m[row][1] *= v.y;
					m.m[row][2] *= v.z;
				}
			});
		}

		int ScaleTranslation(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			double scale = L_().checknumber(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) {
				for (int row = 0; row < 3; ++row)
					m.m[row][3] *= scale;
			});
		}

		/// The new rotation's rows times the old columns' lengths, as stock does it
		int SetAngles(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto rotation = Rotation(AngleArg(L, 2));
			return InPlace(L, [&](Matrix4x4d& m) {
				auto lengths = ColumnLengths(m);
				for (int i = 0; i < 3; ++i)
					for (int j = 0; j < 3; ++j)
						m.m[i][j] = rotation.m[i][j] * lengths[static_cast<std::size_t>(i)];
			});
		}

		int SetScale(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto v = VectorArg(L, 2);
			return InPlace(L, [&](Matrix4x4d& m) {
				for (int column = 0; column < 3; ++column)
					SetColumn(m, column, StockNormalized(Column(m, column)) * v[static_cast<std::size_t>(column)]);
			});
		}

		/// MatrixAngles of the columns normalized, so scale doesn't change it
		int GetAngles(lua_State* L)
		{
			const auto& api = L_();
			auto m = Get(L, 1);
			math::Matrix3x4d normalized;
			for (int column = 0; column < 3; ++column)
				normalized.SetColumn(column, StockNormalized(Column(m, column)));
			auto angles = math::MatrixAngles(normalized);
			// laid out as GMod pushes an Angle
			auto* bytes = static_cast<std::byte*>(api.newuserdata(L, StockVectorSize));
			auto* value = bytes + InlineValueOffset;
			std::memcpy(bytes + ValueOffset, &value, sizeof(value));
			bytes[TypeOffset] = static_cast<std::byte>(TypeAngle);
			std::memcpy(value, &angles, sizeof(angles));
			api.getfield(L, RegistryIndex, "Angle");
			api.setmetatable(L, -2);
			return 1;
		}

		int GetTransposed(lua_State* L)
		{
			auto m = Get(L, 1);
			Matrix4x4d out;
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
					out.m[i][j] = m.m[j][i];
			return Push(L, out);
		}

		constexpr std::pair<const char*, CFunction> Functions[] = {
			{"__eq", Eq},
			{"__add", AddSub<1>},
			{"__sub", AddSub<-1>},
			{"__unm", Unm},
			{"__mul", Mul},
			{"__tostring", ToString},
			{"Add", AddInPlace},
			{"Sub", SubInPlace},
			{"Mul", MulInPlace},
			{"Set", Set},
			{"ToTable", ToTable},
			{"Unpack", Unpack},
			{"SetUnpacked", SetUnpacked},
			{"Identity", Identity},
			{"Zero", Zero},
			{"IsIdentity", IsIdentity},
			{"IsZero", IsZero},
			{"IsRotationMatrix", IsRotationMatrix},
			{"Invert", Invert},
			{"GetInverse", GetInverse},
			{"InvertTR", InvertTR},
			{"InvertTR2", InvertTR2},
			{"GetInverseTR", GetInverseTR},
			{"GetForward", GetForward},
			{"GetRight", GetRight},
			{"GetUp", GetUp},
			{"SetForward", SetColumnFn<0, 1>},
			{"SetRight", SetColumnFn<1, -1>},
			{"SetUp", SetColumnFn<2, 1>},
			{"GetField", GetField},
			{"SetField", SetField},
			{"Translate", Translate},
			{"Rotate", Rotate},
			{"Scale", Scale},
			{"GetTranslation", GetTranslation},
			{"SetTranslation", SetColumnFn<3, 1>},
			{"GetAngles", GetAngles},
			{"GetScale", GetScale},
			{"SetAngles", SetAngles},
			{"SetScale", SetScale},
			{"ScaleTranslation", ScaleTranslation},
			{"GetTransposed", GetTransposed},
		};
	}

	std::expected<void, std::string> InstallMatrixLibrary(const Api& api, lua_State* L)
	{
		api_ = &api;
		int top = api.gettop(L);
		api.getfield(L, RegistryIndex, "VMatrix");
		int metatable = api.gettop(L);
		if (api.type(L, metatable) != Table)
		{
			api.settop(L, top);
			return std::unexpected("no VMatrix metatable in the registry");
		}

		api.getfield(L, metatable, "MetaID");
		bool isMatrix = api.type(L, -1) == Number && api.tonumber(L, -1) == TypeMatrix;
		api.settop(L, metatable);
		if (!isMatrix)
		{
			api.settop(L, top);
			return std::unexpected("registry.VMatrix isn't the VMatrix metatable");
		}

		for (const auto& [name, function] : Functions)
		{
			api.pushvalue(L, metatable);
			api.pushcclosure(L, function, 1);
			api.setfield(L, metatable, name);
		}

		api.pushvalue(L, metatable);
		api.pushcclosure(L, New, 1);
		api.setfield(L, GlobalsIndex, "Matrix");

		api.settop(L, top);
		return {};
	}
}
