#pragma once

#include "gmx/patching/patch.h"

#include <string_view>

// How a GMX client and a GMX server find each other, on top of the engine's own connect.
// - A GMX client sends a probe (a connectionless '~' packet with GMX's tag) along with its challenge request and its
//   connect. Stock servers ignore it.
// - A GMX server remembers who probed lately, and tags its S2C_CONNECTION to them. A stock client never probes, so it
//   never sees a tag.
// - The client takes the tag off and knows the server runs GMX, and which protocol. No tag: a stock server.
// A GMX server turns clients that didn't probe away with a message, unless started with -gmx_allow_stock. The
// rejection carries GMX's tag too: a GMX client whose probes were lost on the way lets the engine connect again (with
// a probe) instead of showing it.
// GMod drops a C2S_CONNECT with anything after its Steam ticket, so the connect itself is left as it is.
// The game hosting a level (singleplayer, listen) is its own server: its client is on loopback, which skips all this,
// and remote players joining it go through the server side while the level is GMX

namespace gmx::engine
{
	inline constexpr std::uint16_t ProtocolVersion = 2;
	inline constexpr std::string_view AllowStockOption = "-gmx_allow_stock";

	enum class ServerKind
	{
		/// Not connected to a remote server: the main menu, singleplayer, or our own listen server
		Local,
		/// Asked a server for a challenge, its answer isn't in yet
		Checking,
		Gmx,
		Stock,
	};

	struct ServerConnection
	{
		ServerKind kind = ServerKind::Local;
		/// The server's protocol, for a GMX server
		int protocol = 0;
	};

	/// Client side: what the server we're connecting or connected to is
	ServerConnection CurrentServer();

	/// The game starts a level of its own, GMX or not: it's the server its client is on
	void HostLevel(bool gmx);

	class HandshakePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine gmx handshake"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
