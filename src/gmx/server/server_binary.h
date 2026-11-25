#pragma once

#include "gmx/platform/module.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

namespace gmx::server
{
	/// What GMX needs from the shipped server.dll, all found by name or checked against the code
	struct ServerBinary
	{
		/// CGlobalEntityList::OnAddEntity(IHandleEntity*, CBaseHandle), called once an entity has its handle
		std::uintptr_t onAddEntity = 0;
		/// CGlobalEntityList::OnRemoveEntity, called from the entity's destructor
		std::uintptr_t onRemoveEntity = 0;
		/// CServerGameDLL::GameFrame(bool)
		std::uintptr_t gameFrame = 0;
		/// CBaseEntity::VPhysicsUpdate(IPhysicsObject*), where physics moves an entity
		std::uintptr_t vphysicsUpdate = 0;
		/// InitLuaClasses: the Lua metatables exist after it, and no script has run yet
		std::uintptr_t initLuaClasses = 0;
		/// g_Lua, the server's ILuaInterface*
		std::uintptr_t luaInterfaceGlobal = 0;

		/// IServerUnknown::GetBaseEntity, in bytes into the vtable
		std::ptrdiff_t getBaseEntitySlot = 0;
		/// CBaseEntity::m_vecAbsOrigin
		std::ptrdiff_t absOriginOffset = 0;
		/// CBaseEntity::m_pPhysicsObject
		std::ptrdiff_t physicsObjectOffset = 0;
		/// CBaseEntity::m_MoveType, a byte
		std::ptrdiff_t moveTypeOffset = 0;
		/// CBaseEntity::m_iEFlags
		std::ptrdiff_t engineFlagsOffset = 0;
		/// CBaseEntity::m_rgflCoordinateFrame, the entity-to-world matrix3x4_t
		std::ptrdiff_t coordinateFrameOffset = 0;
		/// CBaseEntity::m_vecOrigin, relative to the parent if there is one
		std::ptrdiff_t localOriginOffset = 0;
		/// CBaseEntity::m_hMoveParent, a CBaseHandle
		std::ptrdiff_t moveParentOffset = 0;

		/// Cached per image, several patches use it
		static std::expected<ServerBinary, std::string> Find(const ModuleImage& image);
	};
}
