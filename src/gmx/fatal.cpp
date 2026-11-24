#include "gmx/fatal.h"

#include "gmx/log.h"
#include "gmx/platform/process.h"

namespace gmx
{
	void Fatal(std::string_view message)
	{
		Log::Error("FATAL: {}", message);
		platform::TerminateCurrentProcess(1);
	}
}
