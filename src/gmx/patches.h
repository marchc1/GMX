#pragma once

#include "gmx/patching/patch_registry.h"

namespace gmx
{
	enum class Host
	{
		Dedicated,
		/// The game client
		Client,
	};

	/// Every GMX patch for the host. The game and the harness both apply this list
	void AddPatches(PatchRegistry& registry, Host host);
}
