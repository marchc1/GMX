#include "gmx/platform/sockets.h"

#include <cerrno>
#include <dlfcn.h>
#include <string>

namespace gmx::platform
{
	void* SocketFunction(std::string_view name)
	{
		return dlsym(RTLD_DEFAULT, std::string(name).c_str());
	}

	SocketResult NothingReceived()
	{
		errno = EWOULDBLOCK;
		return -1;
	}
}
