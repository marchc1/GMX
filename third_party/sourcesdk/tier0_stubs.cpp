// Just enough tier0 for the reference mathlib to link without the game. An SDK assert fails the test run
#include "tier0/dbg.h"
#include "tier0/platform.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

const CPUInformation* GetCPUInformation()
{
	static CPUInformation info = [] {
		CPUInformation cpu{};
		cpu.m_Size = sizeof(CPUInformation);
		cpu.m_bSSE = true;
		cpu.m_bSSE2 = true;
		return cpu;
	}();
	return &info;
}

void _SpewInfo(SpewType_t, const tchar* file, int line)
{
	std::fprintf(stderr, "SDK assert at %s:%d: ", file, line);
}

SpewRetval_t _SpewMessage(const tchar* message, ...)
{
	va_list args;
	va_start(args, message);
	std::vfprintf(stderr, message, args);
	va_end(args);
	std::fputc('\n', stderr);
	return SPEW_ABORT;
}

void _ExitOnFatalAssert(const tchar*, int)
{
	std::abort();
}

bool ShouldUseNewAssertDialog()
{
	return false;
}

bool DoNewAssertDialog(const tchar*, int, const tchar*)
{
	return false;
}

void CallAssertFailedNotifyFunc(const char*, int, const char*)
{
}

bool HushAsserts()
{
	return false;
}
