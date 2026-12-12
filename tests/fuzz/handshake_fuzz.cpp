#include "gmx/engine/handshake_packet.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace handshake = gmx::engine::handshake;

// A packet off the wire as the handshake's receive and send hooks read it. The first two bytes pick the challenge's
// offset in a connect, the rest is the packet
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	if (size < 2)
		return 0;
	int offset = static_cast<std::int8_t>(data[0]) * 4 + data[1];
	// a copy the size of the packet, so reading past it shows
	std::vector<char> packet(data + 2, data + size);
	const char* buffer = packet.empty() ? nullptr : packet.data();
	int length = static_cast<int>(packet.size());

	handshake::Tag tag{};
	for (char type : {handshake::ChallengeRequest, handshake::Connect, handshake::Probe, handshake::Connection, handshake::Reject})
	{
		if (!handshake::IsConnectionless(buffer, length, type))
			continue;
		if (auto stripped = handshake::WithoutTag(buffer, length, tag))
		{
			if (*stripped < 5 || *stripped > length)
				std::abort();
			// a stripped packet is still one of its type
			if (!handshake::IsConnectionless(buffer, *stripped, type))
				std::abort();
		}
		if (type == handshake::Connect)
			static_cast<void>(handshake::ChallengeIn(buffer, length, offset));
	}

	// the send hook's tagging of the server's yes
	char tagged[2048];
	if (handshake::IsConnectionless(buffer, length, handshake::Connection) && length + static_cast<int>(sizeof(handshake::Tag)) <= static_cast<int>(sizeof(tagged)))
	{
		std::memcpy(tagged, buffer, packet.size());
		auto ours = handshake::MakeTag(tag.network, tag.reason);
		std::memcpy(tagged + length, &ours, sizeof(ours));
		handshake::Tag back{};
		auto stripped = handshake::WithoutTag(tagged, length + static_cast<int>(sizeof(ours)), back);
		if (!stripped || *stripped != length || back.network != tag.network)
			std::abort();
	}
	return 0;
}
