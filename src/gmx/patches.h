#pragma once

#include "gmx/patching/patch_registry.h"

namespace gmx
{
	enum class Host
	{
		Dedicated,
		/// The game client. Only what's built for it so far: Step 7 adds the rest
		Client,
	};

	/// Every GMX patch for the host. The game and the harness both apply this list
	void AddPatches(PatchRegistry& registry, Host host);
}
