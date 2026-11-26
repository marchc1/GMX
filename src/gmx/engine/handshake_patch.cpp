#include "gmx/engine/handshake_patch.h"

#include "gmx/activation.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <winsock2.h>

namespace gmx::engine
{
	namespace
	{
		constexpr std::int32_t Connectionless = -1;
		constexpr char ChallengeRequest = 'q';
		constexpr char Connect = 'k';
		constexpr char Probe = '~';
		constexpr char Connection = 'B';
		constexpr char Reject = '9';

		// C2S_CONNECT: header, 'k', protocol, auth protocol, challenge, then the client's challenge
		constexpr int ClientChallengeOffset = 17;

		constexpr char RejectMessage[] = "This server runs GMX (double-precision worlds) and only takes GMX clients.\n"
										 "Start Garry's Mod with -gmx and GMX installed to join.";

		constexpr auto ProbeLifetime = std::chrono::seconds(60);
		constexpr auto RejectInterval = std::chrono::seconds(1);
		/// A GMX client turned away as if it hadn't probed (its probes were lost) lets the engine send its connect again
		/// this many times before it shows the rejection
		constexpr int RejectRetries = 3;
		/// Test aid: the client drops its first two probes, as a lossy network might
		constexpr std::string_view LoseProbesOption = "-gmx_test_lose_probes";

#pragma pack(push, 1)
		struct Tag
		{
			char magic[4];
			std::uint16_t version;
			std::uint32_t capabilities;
			char magicEnd[4];
		};
#pragma pack(pop)
		static_assert(sizeof(Tag) == 14);

		using SendToFn = int(WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
		using RecvFromFn = int(WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
		using Clock = std::chrono::steady_clock;

		struct State
		{
			std::vector<Detour> detours;
			SendToFn sendTo = nullptr;
			RecvFromFn recvFrom = nullptr;
			bool allowStock = false;

			std::atomic<ServerKind> kind = ServerKind::Local;
			std::atomic<int> protocol = 0;
			std::atomic<int> rejectRetries = 0;
			std::atomic<int> probesToLose = 0;

			std::mutex mutex;
			// server: who probed lately, and who was turned away lately
			std::unordered_map<std::uint64_t, Clock::time_point> probed;
			std::unordered_map<std::uint64_t, Clock::time_point> rejected;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		bool IsConnectionless(const char* buffer, int length, char type)
		{
			if (!buffer || length < 5)
				return false;
			std::int32_t header;
			std::memcpy(&header, buffer, sizeof(header));
			return header == Connectionless && buffer[4] == type;
		}

		Tag OurTag()
		{
			Tag tag{};
			std::memcpy(tag.magic, "GMX!", 4);
			tag.version = ProtocolVersion;
			std::memcpy(tag.magicEnd, "!XMG", 4);
			return tag;
		}

		/// The packet's length without a tag at its end, if it has one
		std::optional<int> WithoutTag(const char* buffer, int length, Tag& tag)
		{
			if (length < 5 + static_cast<int>(sizeof(Tag)))
				return std::nullopt;
			std::memcpy(&tag, buffer + length - sizeof(Tag), sizeof(Tag));
			if (std::memcmp(tag.magic, "GMX!", 4) != 0 || std::memcmp(tag.magicEnd, "!XMG", 4) != 0)
				return std::nullopt;
			return length - static_cast<int>(sizeof(Tag));
		}

		std::uint64_t AddressKey(const sockaddr* address)
		{
			if (!address || address->sa_family != AF_INET)
				return 0;
			const auto* in = reinterpret_cast<const sockaddr_in*>(address);
			return (static_cast<std::uint64_t>(in->sin_addr.s_addr) << 16) | in->sin_port;
		}

		void SendProbe(SOCKET socket, const sockaddr* to, int toLength)
		{
			if (Current().probesToLose > 0)
			{
				--Current().probesToLose;
				return;
			}
			char packet[5 + sizeof(Tag)];
			std::memcpy(packet, &Connectionless, 4);
			packet[4] = Probe;
			auto tag = OurTag();
			std::memcpy(packet + 5, &tag, sizeof(tag));
			Current().sendTo(socket, packet, static_cast<int>(sizeof(packet)), 0, to, toLength);
		}

		bool Probed(const sockaddr* from)
		{
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			auto found = state.probed.find(AddressKey(from));
			return found != state.probed.end() && Clock::now() - found->second < ProbeLifetime;
		}

		void SendReject(SOCKET socket, const char* connect, int length, const sockaddr* to, int toLength)
		{
			auto& state = Current();
			{
				// rejections mustn't be an amplifier: one a second per address at most
				std::scoped_lock lock(state.mutex);
				auto now = Clock::now();
				auto& last = state.rejected[AddressKey(to)];
				if (now - last < RejectInterval)
					return;
				last = now;
			}
			std::int32_t challenge = 0;
			if (length >= ClientChallengeOffset + 4)
				std::memcpy(&challenge, connect + ClientChallengeOffset, 4);
			// tagged after the message's end, which a stock client never reads, so a GMX client knows it's GMX's
			char packet[9 + sizeof(RejectMessage) + sizeof(Tag)];
			std::memcpy(packet, &Connectionless, 4);
			packet[4] = Reject;
			std::memcpy(packet + 5, &challenge, 4);
			std::memcpy(packet + 9, RejectMessage, sizeof(RejectMessage));
			auto tag = OurTag();
			std::memcpy(packet + 9 + sizeof(RejectMessage), &tag, sizeof(tag));
			state.sendTo(socket, packet, static_cast<int>(sizeof(packet)), 0, to, toLength);
		}

		int WSAAPI SendToHook(SOCKET socket, const char* buffer, int length, int flags, const sockaddr* to, int toLength)
		{
			auto& state = Current();
			bool challenge = IsConnectionless(buffer, length, ChallengeRequest);
			if (challenge || IsConnectionless(buffer, length, Connect))
				SendProbe(socket, to, toLength);
			if (challenge)
			{
				state.rejectRetries = 0;
				state.kind = ServerKind::Checking;
				state.protocol = 0;
				SetWideOrigins(false);
			}

			// the server's yes, tagged for a client that probed
			char tagged[2048];
			if (!IsConnectionless(buffer, length, Connection) || !Probed(to) || length + static_cast<int>(sizeof(Tag)) > static_cast<int>(sizeof(tagged)))
				return state.sendTo(socket, buffer, length, flags, to, toLength);
			std::memcpy(tagged, buffer, length);
			auto tag = OurTag();
			std::memcpy(tagged + length, &tag, sizeof(tag));
			int sent = state.sendTo(socket, tagged, length + static_cast<int>(sizeof(tag)), flags, to, toLength);
			return sent == length + static_cast<int>(sizeof(tag)) ? length : sent;
		}

		/// Not for the engine: as if nothing had come in
		int Swallow()
		{
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}

		int WSAAPI RecvFromHook(SOCKET socket, char* buffer, int length, int flags, sockaddr* from, int* fromLength)
		{
			auto& state = Current();
			int got = state.recvFrom(socket, buffer, length, flags, from, fromLength);
			if (got <= 0)
				return got;

			Tag tag;
			if (IsConnectionless(buffer, got, Probe))
			{
				if (WithoutTag(buffer, got, tag) == 5)
				{
					std::scoped_lock lock(state.mutex);
					auto now = Clock::now();
					std::erase_if(state.probed, [&](const auto& entry) { return now - entry.second > ProbeLifetime; });
					state.probed[AddressKey(from)] = now;
				}
				return Swallow();
			}

			if (IsConnectionless(buffer, got, Connect) && !state.allowStock && !Probed(from))
			{
				Log::Info("handshake: turned away a client without GMX");
				SendReject(socket, buffer, got, from, fromLength ? *fromLength : 0);
				return Swallow();
			}

			// a GMX server that didn't see this client's probes: the engine sends its connect again, with a probe
			if (IsConnectionless(buffer, got, Reject))
			{
				auto stripped = WithoutTag(buffer, got, tag);
				if (!stripped)
					return got;
				if (state.rejectRetries++ < RejectRetries)
				{
					Log::Info("handshake: a GMX server didn't see our probe, connecting again");
					return Swallow();
				}
				return *stripped;
			}

			if (IsConnectionless(buffer, got, Connection))
			{
				auto stripped = WithoutTag(buffer, got, tag);
				state.protocol = stripped ? tag.version : 0;
				state.kind = stripped ? ServerKind::Gmx : ServerKind::Stock;
				SetWideOrigins(stripped.has_value());
				Log::Info("handshake: the server is {}", stripped ? std::format("GMX (protocol {})", tag.version) : "stock");
				return stripped ? *stripped : got;
			}
			return got;
		}
	}

	ServerConnection CurrentServer()
	{
		const auto& state = Current();
		return {.kind = state.kind.load(), .protocol = state.protocol.load()};
	}

	std::expected<void, std::string> HandshakePatch::Apply(const ModuleImage&)
	{
		auto ws2 = GetModuleHandleW(L"ws2_32.dll");
		if (!ws2)
			ws2 = LoadLibraryW(L"ws2_32.dll");
		if (!ws2)
			return std::unexpected("ws2_32.dll isn't there");
		auto& state = Current();
		state.allowStock = platform::HasLaunchOption(AllowStockOption);
		if (platform::HasLaunchOption(LoseProbesOption))
			state.probesToLose = 2;
		// every client of a server that turns stock away can take doubles
		if (platform::IsDedicatedServer())
			OnGmxSwitch([](bool on) { SetWideOrigins(on && !Current().allowStock); });
		auto hook = [&](const char* name, void* replacement, void** original) -> std::expected<void, std::string> {
			auto* target = reinterpret_cast<void*>(GetProcAddress(ws2, name));
			if (!target)
				return std::unexpected(std::format("ws2_32.dll has no {}", name));
			auto detour = Detour::Create(target, replacement);
			if (!detour)
				return std::unexpected(detour.error());
			*original = detour->Original<void*>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detours.push_back(std::move(*detour));
			return {};
		};
		if (auto hooked = hook("sendto", reinterpret_cast<void*>(&SendToHook), reinterpret_cast<void**>(&state.sendTo)); !hooked)
			return hooked;
		return hook("recvfrom", reinterpret_cast<void*>(&RecvFromHook), reinterpret_cast<void**>(&state.recvFrom));
	}
}
