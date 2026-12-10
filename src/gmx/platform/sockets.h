#pragma once

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#endif

#include <cstddef>
#include <string_view>

// The socket calls GMX detours, with the system's own types: a detour has to match them exactly

namespace gmx::platform
{
#if defined(_WIN32)
	using Socket = SOCKET;
	using SocketResult = int;
	using BufferLength = int;
	using AddressLength = int;
#define GMX_SOCKET_API WSAAPI
#else
	using Socket = int;
	using SocketResult = ssize_t;
	using BufferLength = std::size_t;
	using AddressLength = socklen_t;
#define GMX_SOCKET_API
#endif

	using SendToFn = SocketResult(GMX_SOCKET_API*)(Socket, const char*, BufferLength, int, const sockaddr*, AddressLength);
	using RecvFromFn = SocketResult(GMX_SOCKET_API*)(Socket, char*, BufferLength, int, sockaddr*, AddressLength*);

	/// sendto, recvfrom, as the game calls them. Null if they aren't there
	void* SocketFunction(std::string_view name);

	/// What a receive returns when nothing has come in, with the error set to say so
	SocketResult NothingReceived();
}
