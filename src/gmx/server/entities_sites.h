#pragma once

#include "gmx/patching/site.h"

// server.dll's sites for the entities patch (entities_patch.h); the rest it uses are in server_binary_sites.h

namespace gmx::server::sites
{
	/// CBaseEntity::VPhysicsGetObjectList: a ragdoll's bones in its m_ragPos order
	inline constexpr Value<int> ObjectListSlot = Value<int>("CBaseEntity::VPhysicsGetObjectList slot").With(Windows64, 169).With(LinuxDev64, 170);
}
