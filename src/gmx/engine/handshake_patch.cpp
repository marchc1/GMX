#include "gmx/engine/handshake_patch.h"

#include "gmx/activation.h"
#include "gmx/engine/handshake_sites.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"
#include "gmx/platform/sockets.h"
#include "gmx/version.h"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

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

		const std::string StockMessage = std::format("This server runs GMX (Garry's Mod Extended) and only takes GMX clients.\n"
													 "Install GMX in Garry's Mod to join: https://github.com/{}/releases/latest\n"
													 "If you have, a Garry's Mod update may have removed it: run the GMX installer "
													 "again to repair it.",
			Repository);

		constexpr auto ProbeLifetime = std::chrono::seconds(60);
		constexpr auto RejectInterval = std::chrono::seconds(1);
		/// How many addresses the server keeps at once, probed or turned away: a flood from many can't grow them past it
		constexpr std::size_t MaxTracked = 65536;
		/// How often addresses past their time are let go
		constexpr auto PruneInterval = std::chrono::seconds(1);
		/// A GMX client turned away as if it hadn't probed (its probes were lost) lets the engine send its connect again
		/// this many times before it shows the rejection
		constexpr int RejectRetries = 3;
		/// Test aid: the client drops its first two probes, as a lossy network might, or as many as follow it
		/// (-gmx_test_lose_probes 100 drops every one, so a GMX server turns it away as a stock client)
		constexpr std::string_view LoseProbesOption = "-gmx_test_lose_probes";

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

		using platform::AddressLength;
		using platform::BufferLength;
		using platform::Socket;
		using platform::SocketResult;
		using Clock = std::chrono::steady_clock;

		/// A client's probe: when, and its network version
		struct ProbeRecord
		{
			Clock::time_point when;
			std::uint32_t network = 0;
		};

		struct State
		{
			std::vector<Detour> detours;
			platform::SendToFn sendTo = nullptr;
			platform::RecvFromFn recvFrom = nullptr;
			bool allowStock = false;
			/// Where C2S_CONNECT has the client's challenge (handshake_sites.h)
			int clientChallengeOffset = 0;

			std::atomic<ServerKind> kind = ServerKind::Local;
			std::atomic<std::uint32_t> network = 0;
			std::atomic<std::uint32_t> newerServerNetwork = 0;
			std::atomic<Rejection> rejection = Rejection::None;
			std::atomic<int> rejectRetries = 0;
			std::atomic<int> probesToLose = 0;

			std::mutex mutex;
			// server: who probed lately, and who was turned away lately
			std::unordered_map<std::uint64_t, ProbeRecord> probed;
			std::unordered_map<std::uint64_t, Clock::time_point> rejected;
			Clock::time_point pruned;
			Clock::time_point turnedAwayLogged;
			int turnedAwaySince = 0;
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

		Tag OurTag(Reason reason = Reason::None)
		{
			Tag tag{};
			std::memcpy(tag.magic, "GMX!", 4);
			tag.network = NetworkVersion;
			tag.reason = reason;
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

		void SendProbe(Socket socket, const sockaddr* to, AddressLength toLength)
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
			Current().sendTo(socket, packet, sizeof(packet), 0, to, toLength);
		}

		/// Logged once a second at most, with how many more there were: a flood doesn't fill the log
		void NoteTurnedAway(const std::string& who)
		{
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			auto now = Clock::now();
			if (now - state.turnedAwayLogged < PruneInterval)
			{
				++state.turnedAwaySince;
				return;
			}
			if (state.turnedAwaySince)
				Log::Info("handshake: turned away {}, and {} more since the last", who, state.turnedAwaySince);
			else
				Log::Info("handshake: turned away {}", who);
			state.turnedAwayLogged = now;
			state.turnedAwaySince = 0;
		}

		/// Addresses past their time go, once a second at most. Under the state's lock
		void Prune(State& state, Clock::time_point now)
		{
			if (now - state.pruned < PruneInterval)
				return;
			state.pruned = now;
			std::erase_if(state.probed, [&](const auto& entry) { return now - entry.second.when > ProbeLifetime; });
			std::erase_if(state.rejected, [&](const auto& entry) { return now - entry.second >= RejectInterval; });
		}

		/// The network version a client probed with lately
		std::optional<std::uint32_t> Probed(const sockaddr* from)
		{
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			auto found = state.probed.find(AddressKey(from));
			if (found == state.probed.end() || Clock::now() - found->second.when >= ProbeLifetime)
				return std::nullopt;
			return found->second.network;
		}

		std::string MismatchMessage(std::uint32_t client)
		{
			if (client < NetworkVersion)
				return std::format("This server runs a newer GMX (network {}, yours is {}).\nUpdate GMX to join: gmx_update in the "
								   "console, or Update in the main menu.",
					NetworkVersion, client);
			return std::format("This server runs an older GMX (network {}, yours is {}).\nIt needs updating before you can join.",
				NetworkVersion, client);
		}

		void SendReject(Socket socket, const char* connect, int length, const sockaddr* to, AddressLength toLength,
			std::string_view message, Reason reason)
		{
			auto& state = Current();
			{
				// rejections mustn't be an amplifier: one a second per address at most
				std::scoped_lock lock(state.mutex);
				auto now = Clock::now();
				Prune(state, now);
				auto key = AddressKey(to);
				auto found = state.rejected.find(key);
				if (found != state.rejected.end() && now - found->second < RejectInterval)
					return;
				if (found == state.rejected.end() && state.rejected.size() >= MaxTracked)
					return;
				state.rejected[key] = now;
			}
			std::int32_t challenge = 0;
			if (length >= state.clientChallengeOffset + 4)
				std::memcpy(&challenge, connect + state.clientChallengeOffset, 4);
			// tagged after the message's end, which a stock client never reads, so a GMX client knows it's GMX's
			std::vector<char> packet(9 + message.size() + 1 + sizeof(Tag));
			std::memcpy(packet.data(), &Connectionless, 4);
			packet[4] = Reject;
			std::memcpy(packet.data() + 5, &challenge, 4);
			std::memcpy(packet.data() + 9, message.data(), message.size());
			packet[9 + message.size()] = '\0';
			auto tag = OurTag(reason);
			std::memcpy(packet.data() + 10 + message.size(), &tag, sizeof(tag));
			state.sendTo(socket, packet.data(), static_cast<BufferLength>(packet.size()), 0, to, toLength);
		}

		SocketResult GMX_SOCKET_API SendToHook(Socket socket, const char* buffer, BufferLength size, int flags, const sockaddr* to,
			AddressLength toLength)
		{
			auto& state = Current();
			int length = static_cast<int>(size);
			bool challenge = IsConnectionless(buffer, length, ChallengeRequest);
			if (challenge || IsConnectionless(buffer, length, Connect))
				SendProbe(socket, to, toLength);
			if (challenge)
			{
				// off to a remote server: the game's own one has shut down
				if (!platform::IsDedicatedServer() && GmxActive())
					SetGmxActive(false);
				state.rejectRetries = 0;
				state.kind = ServerKind::Checking;
				state.network = 0;
				state.rejection = Rejection::None;
				SetWideOrigins(false);
			}

			// the server's yes, tagged for a client that probed
			char tagged[2048];
			if (!GmxActive() || !IsConnectionless(buffer, length, Connection) || !Probed(to) || length + static_cast<int>(sizeof(Tag)) > static_cast<int>(sizeof(tagged)))
				return state.sendTo(socket, buffer, size, flags, to, toLength);
			std::memcpy(tagged, buffer, length);
			auto tag = OurTag();
			std::memcpy(tagged + length, &tag, sizeof(tag));
			auto sent = state.sendTo(socket, tagged, size + sizeof(tag), flags, to, toLength);
			return sent == static_cast<SocketResult>(size + sizeof(tag)) ? static_cast<SocketResult>(size) : sent;
		}

		/// Not for the engine: as if nothing had come in
		SocketResult Swallow()
		{
			return platform::NothingReceived();
		}

		SocketResult GMX_SOCKET_API RecvFromHook(Socket socket, char* buffer, BufferLength length, int flags, sockaddr* from,
			AddressLength* fromLength)
		{
			auto& state = Current();
			auto received = state.recvFrom(socket, buffer, length, flags, from, fromLength);
			if (received <= 0)
				return received;
			int got = static_cast<int>(received);

			Tag tag;
			if (IsConnectionless(buffer, got, Probe))
			{
				if (WithoutTag(buffer, got, tag) == 5)
				{
					std::scoped_lock lock(state.mutex);
					auto now = Clock::now();
					Prune(state, now);
					auto key = AddressKey(from);
					if (state.probed.size() < MaxTracked || state.probed.contains(key))
						state.probed[key] = {now, tag.network};
				}
				return Swallow();
			}

			if (IsConnectionless(buffer, got, Connect) && GmxActive())
			{
				auto network = Probed(from);
				if (network && *network != NetworkVersion)
				{
					NoteTurnedAway(std::format("a GMX client of network {}", *network));
					SendReject(socket, buffer, got, from, fromLength ? *fromLength : 0, MismatchMessage(*network), Reason::Mismatch);
					return Swallow();
				}
				if (!network && !state.allowStock)
				{
					NoteTurnedAway("a client without GMX");
					SendReject(socket, buffer, got, from, fromLength ? *fromLength : 0, StockMessage, Reason::NotProbed);
					return Swallow();
				}
			}

			// a GMX server that didn't see this client's probes: the engine sends its connect again, with a probe
			if (IsConnectionless(buffer, got, Reject))
			{
				auto stripped = WithoutTag(buffer, got, tag);
				if (!stripped)
					return got;
				if (tag.reason == Reason::Mismatch)
				{
					Log::Info("handshake: the server's network is {}, ours {}", tag.network, NetworkVersion);
					if (tag.network > NetworkVersion)
						state.newerServerNetwork = tag.network;
					state.network = tag.network;
					state.rejection = tag.network > NetworkVersion ? Rejection::ServerNewer : Rejection::ServerOlder;
					// turned away for good: back to the menu
					state.kind = ServerKind::Local;
					return *stripped;
				}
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
				state.network = stripped ? tag.network : 0;
				state.kind = stripped ? ServerKind::Gmx : ServerKind::Stock;
				SetWideOrigins(stripped.has_value());
				Log::Info("handshake: the server is {}", stripped ? std::format("GMX (network {})", tag.network) : "stock");
				return stripped ? *stripped : got;
			}
			return got;
		}
	}

	ServerConnection CurrentServer()
	{
		const auto& state = Current();
		return {.kind = state.kind.load(), .network = state.network.load(), .rejection = state.rejection.load()};
	}

	std::uint32_t TakeNewerServerNetwork()
	{
		return Current().newerServerNetwork.exchange(0);
	}

	void HostLevel(bool gmx)
	{
		auto& state = Current();
		state.kind = ServerKind::Local;
		state.network = gmx ? NetworkVersion : 0;
		state.rejection = Rejection::None;
		SetWideOrigins(gmx && !state.allowStock);
	}

	std::expected<void, std::string> HandshakePatch::Apply(const ModuleImage&)
	{
		auto challengeOffset = sites::ClientChallengeOffset.Get();
		if (!challengeOffset)
			return std::unexpected(challengeOffset.error());
		auto& state = Current();
		state.clientChallengeOffset = *challengeOffset;
		state.allowStock = platform::HasLaunchOption(AllowStockOption);
		if (platform::HasLaunchOption(LoseProbesOption))
		{
			int count = 2;
			if (auto value = platform::LaunchOptionValue(LoseProbesOption))
				std::from_chars(value->data(), value->data() + value->size(), count);
			state.probesToLose = count;
		}
		// every client of a server that turns stock away can take doubles
		if (platform::IsDedicatedServer())
			OnGmxSwitch([](bool on) { SetWideOrigins(on && !Current().allowStock); });
		auto hook = [&](const char* name, void* replacement, void** original) -> std::expected<void, std::string> {
			auto* target = platform::SocketFunction(name);
			if (!target)
				return std::unexpected(std::format("no {}", name));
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
