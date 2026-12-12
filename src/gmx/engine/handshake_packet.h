#pragma once

#include <cstdint>
#include <cstring>
#include <optional>

// The handshake's connectionless packets: Source's -1 header and type byte, and GMX's tag at the end of the ones it
// sends. Anyone can send these: everything here checks the length before it reads

namespace gmx::engine::handshake
{
	inline constexpr std::int32_t Connectionless = -1;
	inline constexpr char ChallengeRequest = 'q';
	inline constexpr char Connect = 'k';
	inline constexpr char Probe = '~';
	inline constexpr char Connection = 'B';
	inline constexpr char Reject = '9';

	/// Why a GMX server turned a client away
	enum class Reason : std::uint8_t
	{
		None,
		/// It didn't see the client's probe
		NotProbed,
		/// Their network versions differ
		Mismatch,
	};

#pragma pack(push, 1)
	struct Tag
	{
		char magic[4];
		std::uint32_t network;
		Reason reason;
		std::uint32_t capabilities;
		char magicEnd[4];
	};
#pragma pack(pop)
	static_assert(sizeof(Tag) == 17);

	inline bool IsConnectionless(const char* buffer, int length, char type)
	{
		if (!buffer || length < 5)
			return false;
		std::int32_t header;
		std::memcpy(&header, buffer, sizeof(header));
		return header == Connectionless && buffer[4] == type;
	}

	inline Tag MakeTag(std::uint32_t network, Reason reason = Reason::None)
	{
		Tag tag{};
		std::memcpy(tag.magic, "GMX!", 4);
		tag.network = network;
		tag.reason = reason;
		std::memcpy(tag.magicEnd, "!XMG", 4);
		return tag;
	}

	/// The packet's length without a tag at its end, if it has one
	inline std::optional<int> WithoutTag(const char* buffer, int length, Tag& tag)
	{
		if (!buffer || length < 5 + static_cast<int>(sizeof(Tag)))
			return std::nullopt;
		std::memcpy(&tag, buffer + length - sizeof(Tag), sizeof(Tag));
		if (std::memcmp(tag.magic, "GMX!", 4) != 0 || std::memcmp(tag.magicEnd, "!XMG", 4) != 0)
			return std::nullopt;
		return length - static_cast<int>(sizeof(Tag));
	}

	/// The client's challenge in its C2S_CONNECT, 0 if the packet is too short to have one
	inline std::int32_t ChallengeIn(const char* connect, int length, int offset)
	{
		std::int32_t challenge = 0;
		if (connect && offset >= 0 && length >= offset + 4)
			std::memcpy(&challenge, connect + offset, 4);
		return challenge;
	}
}
