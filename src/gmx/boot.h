#pragma once

namespace gmx
{
	/// How many patches applied and failed so far
	struct BootStatus
	{
		int applied = 0;
		int failed = 0;
	};

	/// Sets up logging and starts patching modules as they load
	void Boot();

	BootStatus CurrentBootStatus();
}
