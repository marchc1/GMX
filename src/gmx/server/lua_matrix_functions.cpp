#include "gmx/server/lua_matrix_functions.h"

#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/lua_wrapping.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <array>
#include <optional>
#include <unordered_map>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using namespace wrapping;

		constexpr std::uint8_t TypeMatrix = 29;
		// m[0][3], m[1][3], m[2][3]
		constexpr std::array<int, 3> Translation = {3, 7, 11};
		// past this many, forget them all: matrices come and go, and only far ones are kept
		constexpr std::size_t MaxKept = 1 << 16;

		struct Kept
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		/// Keyed by the matrix's floats. Lua runs on the game thread
		std::unordered_map<const float*, Kept>& KeptTranslations()
		{
			static std::unordered_map<const float*, Kept> kept;
			return kept;
		}

		math::Vector3f FloatTranslation(const float* m)
		{
			return {m[Translation[0]], m[Translation[1]], m[Translation[2]]};
		}

		/// Rotation and scale times a vector: the floats' 3x3
		math::Vector3d Rotate(const float* m, const math::Vector3d& v)
		{
			return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[4] * v.x + m[5] * v.y + m[6] * v.z, m[8] * v.x + m[9] * v.y + m[10] * v.z};
		}

		bool Far(const math::Vector3d& v)
		{
			return vphysics::IsFar(v);
		}

		/// After stock wrote the result's floats: its translation from the doubles, if any went in
		void Keep(float* m, const math::Vector3d& translation, bool doublesWentIn)
		{
			if (doublesWentIn)
				SetMatrixTranslation(m, translation);
		}

		bool HasDoubles(const float* m)
		{
			return m && KeptTranslations().contains(m) && mirror::SameBits(KeptTranslations().at(m).floats, FloatTranslation(m));
		}

		int GetTranslation(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			int results = CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (HasDoubles(m) && vector)
				vector->Set(MatrixTranslation(m));
			return results;
		}

		int SetTranslation(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto value = VectorArgument(L, 2);
			int results = CallOriginal(L);
			if (m && value)
				SetMatrixTranslation(m, *value);
			return results;
		}

		int Translate(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto by = VectorArgument(L, 2);
			auto before = m ? MatrixTranslation(m) : math::Vector3d{};
			std::array<float, 16> rotation{};
			if (m)
				std::copy_n(m, 16, rotation.begin());
			int results = CallOriginal(L);
			if (m && by)
			{
				auto after = before + Rotate(rotation.data(), *by);
				Keep(m, after, Far(after) || HasDoubles(m));
			}
			return results;
		}

		int ScaleTranslation(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			bool doubles = HasDoubles(m);
			auto before = m ? MatrixTranslation(m) : math::Vector3d{};
			double scale = Lua().type(L, 2) == lua::Number ? Lua().tonumber(L, 2) : 1.0;
			int results = CallOriginal(L);
			if (m)
				Keep(m, before * scale, doubles);
			return results;
		}

		/// 1-based row of a translation field, if (row, column) is one
		std::optional<int> TranslationRow(lua_State* L, int rowIndex, int columnIndex)
		{
			const auto& api = Lua();
			if (api.type(L, rowIndex) != lua::Number || api.type(L, columnIndex) != lua::Number)
				return std::nullopt;
			int row = static_cast<int>(api.tonumber(L, rowIndex));
			int column = static_cast<int>(api.tonumber(L, columnIndex));
			if (column != 4 || row < 1 || row > 3)
				return std::nullopt;
			return row;
		}

		double Component(const math::Vector3d& v, int row)
		{
			return row == 1 ? v.x : row == 2 ? v.y : v.z;
		}

		void SetComponent(math::Vector3d& v, int row, double value)
		{
			(row == 1 ? v.x : row == 2 ? v.y : v.z) = value;
		}

		int GetField(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto row = TranslationRow(L, 2, 3);
			int results = CallOriginal(L);
			if (row && HasDoubles(m) && results >= 1)
			{
				Lua().settop(L, 0);
				Lua().pushnumber(L, Component(MatrixTranslation(m), *row));
				return 1;
			}
			return results;
		}

		int SetField(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto row = TranslationRow(L, 2, 3);
			auto translation = m ? MatrixTranslation(m) : math::Vector3d{};
			double value = Lua().type(L, 4) == lua::Number ? Lua().tonumber(L, 4) : 0.0;
			int results = CallOriginal(L);
			if (m && row)
			{
				SetComponent(translation, *row, value);
				Keep(m, translation, Far(translation) || HasDoubles(m));
			}
			return results;
		}

		int Set(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto* other = MatrixAt(L, 2);
			bool doubles = HasDoubles(other);
			auto translation = other ? MatrixTranslation(other) : math::Vector3d{};
			int results = CallOriginal(L);
			if (m)
				Keep(m, translation, doubles);
			return results;
		}

		/// a * b's translation: a's rotation times b's, plus a's
		math::Vector3d Product(const float* a, const float* b)
		{
			return Rotate(a, MatrixTranslation(b)) + MatrixTranslation(a);
		}

		int MulInPlace(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto* other = MatrixAt(L, 2);
			bool doubles = HasDoubles(m) || HasDoubles(other);
			auto translation = (m && other) ? Product(m, other) : math::Vector3d{};
			int results = CallOriginal(L);
			if (m && other)
				Keep(m, translation, doubles);
			return results;
		}

		int MetaMul(lua_State* L)
		{
			auto* a = MatrixAt(L, 1);
			auto* b = MatrixAt(L, 2);
			auto vector = VectorArgument(L, 2);
			bool doubles = HasDoubles(a) || HasDoubles(b) || (vector && vphysics::IsFar(*vector));
			std::optional<math::Vector3d> result;
			if (a && b)
				result = Product(a, b);
			else if (a && vector)
				result = Rotate(a, *vector) + MatrixTranslation(a);
			int results = CallOriginal(L);
			if (!doubles || !result || results < 1)
				return results;
			if (auto* product = MatrixAt(L, 1))
				SetMatrixTranslation(product, *result);
			else if (auto out = lua::VectorRef::At(Lua(), L, 1))
				out->Set(*result);
			return results;
		}

		template <int Sign>
		int MetaAddSub(lua_State* L)
		{
			auto* a = MatrixAt(L, 1);
			auto* b = MatrixAt(L, 2);
			bool doubles = HasDoubles(a) || HasDoubles(b);
			auto translation = (a && b) ? MatrixTranslation(a) + MatrixTranslation(b) * static_cast<double>(Sign) : math::Vector3d{};
			int results = CallOriginal(L);
			if (doubles && a && b && results >= 1)
			{
				if (auto* sum = MatrixAt(L, 1))
					SetMatrixTranslation(sum, translation);
			}
			return results;
		}

		int InPlaceAddSub(lua_State* L, double sign)
		{
			auto* a = MatrixAt(L, 1);
			auto* b = MatrixAt(L, 2);
			bool doubles = HasDoubles(a) || HasDoubles(b);
			auto translation = (a && b) ? MatrixTranslation(a) + MatrixTranslation(b) * sign : math::Vector3d{};
			int results = CallOriginal(L);
			if (a && b)
				Keep(a, translation, doubles);
			return results;
		}

		int AddInPlace(lua_State* L) { return InPlaceAddSub(L, 1.0); }
		int SubInPlace(lua_State* L) { return InPlaceAddSub(L, -1.0); }

		int MetaUnm(lua_State* L)
		{
			auto* a = MatrixAt(L, 1);
			bool doubles = HasDoubles(a);
			auto translation = a ? -MatrixTranslation(a) : math::Vector3d{};
			int results = CallOriginal(L);
			if (doubles && results >= 1)
			{
				if (auto* negated = MatrixAt(L, 1))
					SetMatrixTranslation(negated, translation);
			}
			return results;
		}

		/// The inverse's translation: minus its rotation (stock already worked it out) times the old translation
		void InverseTranslation(float* inverse, const math::Vector3d& translation)
		{
			SetMatrixTranslation(inverse, -Rotate(inverse, translation));
		}

		int InvertInPlace(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			bool doubles = HasDoubles(m);
			auto translation = m ? MatrixTranslation(m) : math::Vector3d{};
			int results = CallOriginal(L);
			if (doubles && m)
				InverseTranslation(m, translation);
			return results;
		}

		int GetInverse(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			bool doubles = HasDoubles(m);
			auto translation = m ? MatrixTranslation(m) : math::Vector3d{};
			int results = CallOriginal(L);
			if (doubles && results >= 1)
			{
				if (auto* inverse = MatrixAt(L, 1))
					InverseTranslation(inverse, translation);
			}
			return results;
		}

		/// e14, e24 and e34 of 16 numbers from index first
		std::optional<math::Vector3d> NumberTranslation(lua_State* L, int first)
		{
			const auto& api = Lua();
			std::array<int, 3> at = {first + 3, first + 7, first + 11};
			for (int i : at)
			{
				if (api.type(L, i) != lua::Number)
					return std::nullopt;
			}
			return math::Vector3d{api.tonumber(L, at[0]), api.tonumber(L, at[1]), api.tonumber(L, at[2])};
		}

		int SetUnpacked(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			auto translation = NumberTranslation(L, 2);
			int results = CallOriginal(L);
			if (m && translation)
				SetMatrixTranslation(m, *translation);
			return results;
		}

		int Unpack(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			int results = CallOriginal(L);
			if (!HasDoubles(m) || results < 16)
				return results;
			const auto& api = Lua();
			auto translation = MatrixTranslation(m);
			for (int row = 1; row <= 3; ++row)
			{
				api.pushnumber(L, Component(translation, row));
				api.insert(L, row * 4);
				api.remove(L, row * 4 + 1);
			}
			return results;
		}

		/// t[row][4] for a table of rows
		void SetRowField(lua_State* L, int table, int row, double value)
		{
			const auto& api = Lua();
			api.pushnumber(L, row);
			api.rawget(L, table);
			if (api.type(L, -1) == lua::Table)
			{
				api.pushnumber(L, 4);
				api.pushnumber(L, value);
				api.rawset(L, -3);
			}
			api.settop(L, -2);
		}

		std::optional<double> RowField(lua_State* L, int table, int row)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			api.pushnumber(L, row);
			api.rawget(L, table);
			std::optional<double> value;
			if (api.type(L, -1) == lua::Table)
			{
				api.pushnumber(L, 4);
				api.rawget(L, -2);
				if (api.type(L, -1) == lua::Number)
					value = api.tonumber(L, -1);
			}
			api.settop(L, top);
			return value;
		}

		int ToTable(lua_State* L)
		{
			auto* m = MatrixAt(L, 1);
			int results = CallOriginal(L);
			if (!HasDoubles(m) || results < 1 || Lua().type(L, 1) != lua::Table)
				return results;
			auto translation = MatrixTranslation(m);
			for (int row = 1; row <= 3; ++row)
				SetRowField(L, 1, row, Component(translation, row));
			return results;
		}

		int NewMatrix(lua_State* L)
		{
			std::optional<math::Vector3d> translation;
			if (Lua().type(L, 1) == lua::Table)
			{
				auto x = RowField(L, 1, 1);
				auto y = RowField(L, 1, 2);
				auto z = RowField(L, 1, 3);
				if (x && y && z)
					translation = math::Vector3d{*x, *y, *z};
			}
			int results = CallOriginal(L);
			if (translation && results >= 1)
			{
				if (auto* m = MatrixAt(L, 1))
					SetMatrixTranslation(m, *translation);
			}
			return results;
		}

		int PhysObjGetPositionMatrix(lua_State* L)
		{
			auto* object = lua::ValueAt(Lua(), L, 1);
			int results = CallOriginal(L);
			auto objects = vphysics::DoublePhysicsObjects();
			if (results >= 1 && object && objects)
			{
				if (auto* m = MatrixAt(L, 1))
					SetMatrixTranslation(m, objects->GetPosition(static_cast<vphysics::GamePhysicsObject*>(object)).position);
			}
			return results;
		}
	}

	float* MatrixAt(lua_State* L, int index)
	{
		const auto& api = Lua();
		if (api.type(L, index) != lua::Userdata)
			return nullptr;
		auto* userdata = api.touserdata(L, index);
		if (!userdata || lua::TypeOf(userdata) != TypeMatrix)
			return nullptr;
		return static_cast<float*>(lua::ValueAt(api, L, index));
	}

	math::Vector3d MatrixTranslation(const float* m)
	{
		auto floats = FloatTranslation(m);
		auto& kept = KeptTranslations();
		auto found = kept.find(m);
		if (found != kept.end() && mirror::SameBits(found->second.floats, floats))
			return found->second.value;
		return math::Vector3d(floats);
	}

	void SetMatrixTranslation(float* m, const math::Vector3d& translation)
	{
		auto floats = mirror::Narrow(translation);
		m[Translation[0]] = floats.x;
		m[Translation[1]] = floats.y;
		m[Translation[2]] = floats.z;
		auto& kept = KeptTranslations();
		if (math::Vector3d(floats) == translation)
		{
			kept.erase(m);
			return;
		}
		if (kept.size() >= MaxKept)
			kept.clear();
		kept[m] = {floats, translation};
	}

	std::expected<void, std::string> InstallMatrixFunctions(const lua::Api& api, lua_State* L)
	{
		struct Wrapper
		{
			const char* meta;
			const char* field;
			lua::CFunction function;
		};
		const Wrapper wrappers[] = {
			{"VMatrix", "GetTranslation", GetTranslation},
			{"VMatrix", "SetTranslation", SetTranslation},
			{"VMatrix", "Translate", Translate},
			{"VMatrix", "ScaleTranslation", ScaleTranslation},
			{"VMatrix", "GetField", GetField},
			{"VMatrix", "SetField", SetField},
			{"VMatrix", "Set", Set},
			{"VMatrix", "Mul", MulInPlace},
			{"VMatrix", "Add", AddInPlace},
			{"VMatrix", "Sub", SubInPlace},
			{"VMatrix", "__mul", MetaMul},
			{"VMatrix", "__add", MetaAddSub<1>},
			{"VMatrix", "__sub", MetaAddSub<-1>},
			{"VMatrix", "__unm", MetaUnm},
			{"VMatrix", "Invert", InvertInPlace},
			{"VMatrix", "InvertTR", InvertInPlace},
			{"VMatrix", "InvertTR2", InvertInPlace},
			{"VMatrix", "GetInverse", GetInverse},
			{"VMatrix", "GetInverseTR", GetInverse},
			{"VMatrix", "SetUnpacked", SetUnpacked},
			{"VMatrix", "Unpack", Unpack},
			{"VMatrix", "ToTable", ToTable},
			{"PhysObj", "GetPositionMatrix", PhysObjGetPositionMatrix},
		};
		std::string missing;
		for (const auto& [meta, field, function] : wrappers)
		{
			if (auto wrapped = Wrap(api, L, meta, field, function); !wrapped)
				missing += (missing.empty() ? "" : ", ") + wrapped.error();
		}
		if (auto wrapped = WrapGlobal(api, L, "Matrix", NewMatrix); !wrapped)
			missing += (missing.empty() ? "" : ", ") + wrapped.error();
		if (!missing.empty())
			return std::unexpected(missing);
		return {};
	}
}
