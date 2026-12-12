#include "gmx/lua/vector_library.h"

#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <format>
#include <utility>

namespace gmx::lua
{
	namespace
	{
		using math::Vector3d;

		// every function is a closure over the Vector metatable
		constexpr int Metatable = UpvalueIndex(1);

		constexpr double FloatEpsilon = 1.1920928955078125e-07;
		constexpr double ZeroTolerance = static_cast<double>(0.01f);

		// set by InstallVectorLibrary, so the hot paths skip LoadedApi's static
		const Api* api_ = nullptr;

		const Api& L_()
		{
			return *api_;
		}

		VectorRef Check(lua_State* L, int index)
		{
			auto vector = VectorRef::At(L_(), L, index);
			if (!vector)
				L_().typerror(L, index, "Vector");
			return *vector;
		}

		Vector3d Get(lua_State* L, int index)
		{
			return Check(L, index).Get();
		}

		bool IsVector(lua_State* L, int index)
		{
			return VectorRef::At(L_(), L, index).has_value();
		}

		int Push(lua_State* L, const Vector3d& value)
		{
			PushVector(L_(), L, value, Metatable);
			return 1;
		}

		int PushNumber(lua_State* L, double value)
		{
			L_().pushnumber(L, value);
			return 1;
		}

		int PushBool(lua_State* L, bool value)
		{
			L_().pushboolean(L, value ? 1 : 0);
			return 1;
		}

		Vector3d Hadamard(const Vector3d& a, const Vector3d& b)
		{
			return {a.x * b.x, a.y * b.y, a.z * b.z};
		}

		Vector3d Quotient(const Vector3d& a, const Vector3d& b)
		{
			return {a.x / b.x, a.y / b.y, a.z / b.z};
		}

		/// VectorNormalize: divides by length + FLT_EPSILON, so zero stays zero
		Vector3d StockNormalized(const Vector3d& v)
		{
			return v * (1.0 / (std::sqrt(math::Dot(v, v)) + FloatEpsilon));
		}

		double Length2DSqr(const Vector3d& v)
		{
			return v.x * v.x + v.y * v.y;
		}

		/// Field from the first letter of a key: x X r, y Y g, z Z b. Writing takes lowercase only
		int FieldOf(lua_State* L, int key, bool writing)
		{
			const auto& api = L_();
			switch (api.type(L, key))
			{
			case Number:
			{
				auto index = static_cast<int>(api.tonumber(L, key));
				return (index >= 1 && index <= 3) ? index - 1 : -1;
			}
			case String:
			{
				switch (api.tolstring(L, key, nullptr)[0])
				{
				case 'x': case 'r': return 0;
				case 'y': case 'g': return 1;
				case 'z': case 'b': return 2;
				case 'X': return writing ? -1 : 0;
				case 'Y': return writing ? -1 : 1;
				case 'Z': return writing ? -1 : 2;
				default: return -1;
				}
			}
			default:
				api.typerror(L, key, "string");
				return -1;
			}
		}

		/// "x y z", like sscanf("%f %f %f"). Fewer than three is no vector
		std::optional<Vector3d> ParseVector(const char* text)
		{
			Vector3d parsed;
			for (std::size_t i = 0; i < 3; ++i)
			{
				char* end = nullptr;
				parsed[i] = std::strtod(text, &end);
				if (end == text)
					return std::nullopt;
				text = end;
			}
			return parsed;
		}

		int New(lua_State* L)
		{
			const auto& api = L_();
			if (auto copy = VectorRef::At(api, L, 1))
				return Push(L, copy->Get());

			if (api.type(L, 1) == String && !api.isnumber(L, 1))
			{
				return Push(L, ParseVector(api.tolstring(L, 1, nullptr)).value_or(Vector3d{}));
			}

			auto component = [&](int index) { return api.isnumber(L, index) ? api.tonumber(L, index) : 0.0; };
			return Push(L, {component(1), component(2), component(3)});
		}

		int Index(lua_State* L)
		{
			const auto& api = L_();

			// methods first: Zero isn't z
			if (api.type(L, 2) == String)
			{
				api.pushvalue(L, 2);
				api.rawget(L, Metatable);
				if (api.type(L, -1) != Nil)
					return 1;
				api.settop(L, 2);
			}

			int field = FieldOf(L, 2, false);
			if (field >= 0)
				return PushNumber(L, Get(L, 1)[static_cast<std::size_t>(field)]);
			return 0;
		}

		int NewIndex(lua_State* L)
		{
			auto vector = Check(L, 1);
			int field = FieldOf(L, 2, true);
			if (field < 0)
				return 0;

			auto value = vector.Get();
			value[static_cast<std::size_t>(field)] = L_().checknumber(L, 3);
			vector.Set(value);
			return 0;
		}

		int Add(lua_State* L) { return Push(L, Get(L, 1) + Get(L, 2)); }
		int Sub(lua_State* L) { return Push(L, Get(L, 1) - Get(L, 2)); }
		int Unm(lua_State* L) { return Push(L, -Get(L, 1)); }

		bool IsNumber(lua_State* L, int index)
		{
			return L_().type(L, index) == Number;
		}

		int Mul(lua_State* L)
		{
			if (IsNumber(L, 2))
				return Push(L, Get(L, 1) * L_().tonumber(L, 2));
			if (IsVector(L, 1))
			{
				auto a = Get(L, 1);
				if (IsVector(L, 2))
					return Push(L, Hadamard(a, Get(L, 2)));
				return Push(L, a * L_().checknumber(L, 2));
			}
			auto scale = L_().checknumber(L, 1);
			return Push(L, Get(L, 2) * scale);
		}

		int Div(lua_State* L)
		{
			if (IsNumber(L, 2))
				return Push(L, Get(L, 1) / L_().tonumber(L, 2));
			if (IsVector(L, 1))
			{
				auto a = Get(L, 1);
				if (IsVector(L, 2))
					return Push(L, Quotient(a, Get(L, 2)));
				return Push(L, a / L_().checknumber(L, 2));
			}
			// stock: n / v is v / n
			auto divisor = L_().checknumber(L, 1);
			return Push(L, Get(L, 2) / divisor);
		}

		int Eq(lua_State* L)
		{
			auto a = VectorRef::At(L_(), L, 1);
			auto b = VectorRef::At(L_(), L, 2);
			return PushBool(L, a && b && a->Get() == b->Get());
		}

		int ToString(lua_State* L)
		{
			auto v = Get(L, 1);
			auto text = std::format("{:f} {:f} {:f}", v.x, v.y, v.z);
			L_().pushlstring(L, text.data(), text.size());
			return 1;
		}

		template <class Op>
		int InPlace(lua_State* L, Op op)
		{
			auto self = Check(L, 1);
			self.Set(op(self.Get()));
			return 0;
		}

		int AddInPlace(lua_State* L) { static_cast<void>(Check(L, 1)); auto other = Get(L, 2); return InPlace(L, [&](const Vector3d& v) { return v + other; }); }
		int SubInPlace(lua_State* L) { static_cast<void>(Check(L, 1)); auto other = Get(L, 2); return InPlace(L, [&](const Vector3d& v) { return v - other; }); }

		int MulInPlace(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			if (IsNumber(L, 2))
			{
				auto scale = L_().tonumber(L, 2);
				return InPlace(L, [&](const Vector3d& v) { return v * scale; });
			}
			if (IsVector(L, 2))
			{
				auto other = Get(L, 2);
				return InPlace(L, [&](const Vector3d& v) { return Hadamard(v, other); });
			}
			// stock takes a VMatrix too, as matrix * vector
			if (auto matrix = MatrixRef::At(L_(), L, 2))
			{
				auto m = matrix->Get();
				return InPlace(L, [&](const Vector3d& v) {
					Vector3d out;
					for (std::size_t row = 0; row < 3; ++row)
						out[row] = (m.m[row][0] * v.x + m.m[row][1] * v.y) + (m.m[row][2] * v.z + m.m[row][3]);
					return out;
				});
			}
			auto scale = L_().checknumber(L, 2);
			return InPlace(L, [&](const Vector3d& v) { return v * scale; });
		}

		int DivInPlace(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			if (IsNumber(L, 2))
			{
				auto divisor = L_().tonumber(L, 2);
				return InPlace(L, [&](const Vector3d& v) { return v / divisor; });
			}
			if (IsVector(L, 2))
			{
				auto other = Get(L, 2);
				return InPlace(L, [&](const Vector3d& v) { return Quotient(v, other); });
			}
			auto divisor = L_().checknumber(L, 2);
			return InPlace(L, [&](const Vector3d& v) { return v / divisor; });
		}

		int Set(lua_State* L) { static_cast<void>(Check(L, 1)); auto other = Get(L, 2); return InPlace(L, [&](const Vector3d&) { return other; }); }

		int SetUnpacked(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			const auto& api = L_();
			Vector3d value{api.checknumber(L, 2), api.checknumber(L, 3), api.checknumber(L, 4)};
			return InPlace(L, [&](const Vector3d&) { return value; });
		}

		int Zero(lua_State* L) { return InPlace(L, [](const Vector3d&) { return Vector3d{}; }); }
		int Negate(lua_State* L) { return InPlace(L, [](const Vector3d& v) { return -v; }); }
		int Normalize(lua_State* L) { return InPlace(L, StockNormalized); }

		int Rotate(lua_State* L)
		{
			static_cast<void>(Check(L, 1));
			auto angle = AngleAt(L_(), L, 2);
			if (!angle)
				L_().typerror(L, 2, "Angle");
			auto matrix = math::AngleMatrix(*angle);
			return InPlace(L, [&](const Vector3d& v) { return math::VectorRotate(v, matrix); });
		}

		int GetNegated(lua_State* L) { return Push(L, -Get(L, 1)); }
		int GetNormal(lua_State* L) { return Push(L, StockNormalized(Get(L, 1))); }

		int Length(lua_State* L) { auto v = Get(L, 1); return PushNumber(L, std::sqrt(math::Dot(v, v))); }
		int LengthSqr(lua_State* L) { auto v = Get(L, 1); return PushNumber(L, math::Dot(v, v)); }
		int Length2D(lua_State* L) { return PushNumber(L, std::sqrt(Length2DSqr(Get(L, 1)))); }
		int Length2DSqrFn(lua_State* L) { return PushNumber(L, Length2DSqr(Get(L, 1))); }

		int Distance(lua_State* L) { auto d = Get(L, 2) - Get(L, 1); return PushNumber(L, std::sqrt(math::Dot(d, d))); }
		int DistToSqr(lua_State* L) { auto d = Get(L, 2) - Get(L, 1); return PushNumber(L, math::Dot(d, d)); }
		int Distance2D(lua_State* L) { return PushNumber(L, std::sqrt(Length2DSqr(Get(L, 2) - Get(L, 1)))); }
		int Distance2DSqr(lua_State* L) { return PushNumber(L, Length2DSqr(Get(L, 2) - Get(L, 1))); }

		int Dot(lua_State* L) { return PushNumber(L, math::Dot(Get(L, 1), Get(L, 2))); }
		int Cross(lua_State* L) { return Push(L, math::Cross(Get(L, 1), Get(L, 2))); }

		int IsZero(lua_State* L)
		{
			auto v = Get(L, 1);
			auto zero = [](double c) { return c > -ZeroTolerance && c < ZeroTolerance; };
			return PushBool(L, zero(v.x) && zero(v.y) && zero(v.z));
		}

		int IsEqualTol(lua_State* L)
		{
			auto a = Get(L, 1);
			auto b = Get(L, 2);
			auto tolerance = L_().checknumber(L, 3);
			auto d = a - b;
			return PushBool(L, std::abs(d.x) <= tolerance && std::abs(d.y) <= tolerance && std::abs(d.z) <= tolerance);
		}

		int WithinAABox(lua_State* L)
		{
			auto v = Get(L, 1);
			auto a = Get(L, 2);
			auto b = Get(L, 3);
			for (std::size_t i = 0; i < 3; ++i)
			{
				// either corner order
				if (v[i] < std::min(a[i], b[i]) || v[i] > std::max(a[i], b[i]))
					return PushBool(L, false);
			}
			return PushBool(L, true);
		}

		int ToTable(lua_State* L)
		{
			const auto& api = L_();
			auto v = Get(L, 1);
			api.createtable(L, 3, 0);
			for (int i = 0; i < 3; ++i)
			{
				api.pushnumber(L, v[static_cast<std::size_t>(i)]);
				api.rawseti(L, -2, i + 1);
			}
			return 1;
		}

		int Unpack(lua_State* L)
		{
			auto v = Get(L, 1);
			PushNumber(L, v.x);
			PushNumber(L, v.y);
			PushNumber(L, v.z);
			return 3;
		}

		constexpr std::pair<const char*, CFunction> Functions[] = {
			{"__index", Index},
			{"__newindex", NewIndex},
			{"__add", Add},
			{"__sub", Sub},
			{"__mul", Mul},
			{"__div", Div},
			{"__unm", Unm},
			{"__eq", Eq},
			{"__tostring", ToString},
			{"Add", AddInPlace},
			{"Sub", SubInPlace},
			{"Mul", MulInPlace},
			{"Div", DivInPlace},
			{"Set", Set},
			{"SetUnpacked", SetUnpacked},
			{"Zero", Zero},
			{"Negate", Negate},
			{"Normalize", Normalize},
			{"Rotate", Rotate},
			{"GetNegated", GetNegated},
			{"GetNormal", GetNormal},
			{"GetNormalized", GetNormal},
			{"Length", Length},
			{"LengthSqr", LengthSqr},
			{"Length2D", Length2D},
			{"Length2DSqr", Length2DSqrFn},
			{"Distance", Distance},
			{"DistToSqr", DistToSqr},
			{"Distance2D", Distance2D},
			{"Distance2DSqr", Distance2DSqr},
			{"Dot", Dot},
			{"DotProduct", Dot},
			{"Cross", Cross},
			{"IsZero", IsZero},
			{"IsEqualTol", IsEqualTol},
			{"WithinAABox", WithinAABox},
			{"ToTable", ToTable},
			{"Unpack", Unpack},
		};
	}

	std::expected<void, std::string> InstallVectorLibrary(const Api& api, lua_State* L)
	{
		api_ = &api;
		int top = api.gettop(L);
		api.getfield(L, RegistryIndex, "Vector");
		int metatable = api.gettop(L);
		if (api.type(L, metatable) != Table)
		{
			api.settop(L, top);
			return std::unexpected("no Vector metatable in the registry");
		}

		api.getfield(L, metatable, "MetaID");
		bool isVector = api.type(L, -1) == Number && api.tonumber(L, -1) == TypeVector;
		api.settop(L, metatable);
		if (!isVector)
		{
			api.settop(L, top);
			return std::unexpected("registry.Vector isn't the Vector metatable");
		}

		for (const auto& [name, function] : Functions)
		{
			api.pushvalue(L, metatable);
			api.pushcclosure(L, function, 1);
			api.setfield(L, metatable, name);
		}

		api.pushvalue(L, metatable);
		api.pushcclosure(L, New, 1);
		api.setfield(L, GlobalsIndex, "Vector");

		api.settop(L, top);
		return {};
	}
}
