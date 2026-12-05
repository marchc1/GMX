#pragma once

namespace gmx
{
	class PatchRegistry;

	/// How many patches applied and failed so far
	struct BootStatus
	{
		int applied = 0;
		int failed = 0;
	};

	/// Patches only one of the DLLs carries (gmx.dll for the client, ghostinj.dll for the dedicated server)
	using AddHostPatchesFn = void (*)(PatchRegistry& registry);

	/// Sets up logging and starts patching modules as they load
	void Boot(AddHostPatchesFn addHostPatches = nullptr);

	BootStatus CurrentBootStatus();
}
