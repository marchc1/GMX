#include "gmx/platform/sockets.h"

#include <string>
#include <windows.h>

namespace gmx::platform
{
	void* SocketFunction(std::string_view name)
	{
		auto ws2 = GetModuleHandleW(L"ws2_32.dll");
		if (!ws2)
			ws2 = LoadLibraryW(L"ws2_32.dll");
		if (!ws2)
			return nullptr;
		return reinterpret_cast<void*>(GetProcAddress(ws2, std::string(name).c_str()));
	}

	SocketResult NothingReceived()
	{
		WSASetLastError(WSAEWOULDBLOCK);
		return SOCKET_ERROR;
	}
}
