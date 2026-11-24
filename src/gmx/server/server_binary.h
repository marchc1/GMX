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

		/// IServerUnknown::GetBaseEntity, in bytes into the vtable
		std::ptrdiff_t getBaseEntitySlot = 0;
		/// CBaseEntity::m_vecAbsOrigin
		std::ptrdiff_t absOriginOffset = 0;

		static std::expected<ServerBinary, std::string> Find(const ModuleImage& image);
	};
}
