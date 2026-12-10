#pragma once

#include "gmx/patching/site.h"

// engine.dll's numbers for the GMX handshake (handshake_patch.h): its sockets are found by name, its packets read
// as the engine lays them out

namespace gmx::engine::sites
{
	/// C2S_CONNECT: header, 'k', protocol, auth protocol, challenge, then the client's challenge. The wire format, the same
	/// on every build
	inline constexpr Value<int> ClientChallengeOffset = Value<int>("C2S_CONNECT: the client's challenge").With({}, 17);
}
