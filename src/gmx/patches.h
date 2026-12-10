#pragma once

#include "gmx/patching/patch_registry.h"

namespace gmx
{
	enum class Host
	{
		/// srcds: the server half
		Dedicated,
		/// The game: the client half, and the server half for its own server (singleplayer, listen)
		Game,
	};

	/// Every GMX patch for the host. The game and the harness both apply this list.
	/// In the game only the server half follows GMX's switch (activation.h); the client half is always hooked
	void AddPatches(PatchRegistry& registry, Host host);
}
