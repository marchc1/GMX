#include "gmx/server/lua_matrix_functions.h"

#include "gmx/lua/matrix_library.h"
#include "gmx/lua/userdata.h"
#include "gmx/server/lua_wrapping.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/vphysics_patch.h"

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using namespace wrapping;

		int PhysObjGetPositionMatrix(lua_State* L)
		{
			auto* object = lua::ValueAt(Lua(), L, 1, lua::TypePhysObj);
			int results = CallOriginal(L);
			auto objects = vphysics::DoublePhysicsObjects();
			if (results >= 1 && object && objects)
			{
				if (auto matrix = lua::MatrixRef::At(Lua(), L, 1))
					matrix->SetTranslation(objects->GetPosition(static_cast<vphysics::GamePhysicsObject*>(object)).position);
			}
			return results;
		}
	}

	std::expected<void, std::string> InstallMatrixFunctions(const lua::Api& api, lua_State* L)
	{
		if (auto library = lua::InstallMatrixLibrary(api, L); !library)
			return library;
		return Wrap(api, L, "PhysObj", "GetPositionMatrix", PhysObjGetPositionMatrix);
	}
}
