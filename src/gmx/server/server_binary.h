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
		/// CBaseEntity::CalcAbsolutePosition(), where a dirty abs transform is worked out again
		std::uintptr_t calcAbsolutePosition = 0;
		/// CBaseEntity::GetParentToWorldTransform(matrix3x4_t& scratch), the parent's or its attachment's matrix
		std::uintptr_t parentToWorldTransform = 0;
		/// AngleMatrix(const QAngle&, const Vector&, matrix3x4_t&)
		std::uintptr_t angleMatrix = 0;
		/// ConcatTransforms(const matrix3x4_t&, const matrix3x4_t&, matrix3x4_t&)
		std::uintptr_t concatTransforms = 0;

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
		/// CBaseEntity::m_angRotation, relative to the parent if there is one
		std::ptrdiff_t localAnglesOffset = 0;
		/// CBaseEntity::m_vecOrigin, relative to the parent if there is one
		std::ptrdiff_t localOriginOffset = 0;
		/// CBaseEntity::m_hMoveParent, a CBaseHandle
		std::ptrdiff_t moveParentOffset = 0;
		/// CBaseEntity::m_iParentAttachment, a byte. 0 when it follows its parent's origin
		std::ptrdiff_t parentAttachmentOffset = 0;

		/// Cached per image, several patches use it
		static std::expected<ServerBinary, std::string> Find(const ModuleImage& image);
	};
}
