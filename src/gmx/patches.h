#pragma once

#include "gmx/patching/patch_registry.h"

namespace gmx
{
	/// Every GMX patch. The game and the harness both apply this list
	void AddPatches(PatchRegistry& registry);
}
