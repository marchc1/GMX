#include "gmx/lua/networked_vectors_patch.h"

#include "gmx/client/client_lua_patch.h"
#include "gmx/engine/bit_buffer.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/lua/lua_api.h"
#include "gmx/lua/userdata.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <string_view>
#include <vector>

namespace gmx::lua
{
	namespace
	{
		constexpr std::string_view MessageName = "NetworkedVar";
		constexpr int AxisBits = 64;

		// The server's sender for one var (server.dll 0x180119ED0 in 2026.12.03): checks its resend time, then
		// UserMessageBegin(filter, "NetworkedVar") and a switch on the value's type
		constexpr const char* SendPattern =
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 80 7C 24 58 00 49 8B F8 48 8B F2 48 8B D9";
		constexpr std::size_t SendReach = 0x100;

		// WRITE_VEC3COORD (server.dll 0x1803755A0): g_pMsgBuffer, or Error() without one, then a jump to
		// bf_write::WriteBitVec3Coord
		constexpr const char* WriteVectorPattern = "48 83 EC 28 48 8B D1 48 8B 0D ?? ?? ?? ?? 48 85 C9 75 0E 48 8D 0D";
		constexpr std::size_t WriteVectorBuffer = 10;
		constexpr std::string_view WriteVectorError = "WriteVec3Coord called with no active message\n";

		// usermessages->HookMessage("NetworkedVar", handler) (client.dll 0x18009FCE4): lea r8, handler / lea rdx, name
		constexpr const char* HookPattern = "4C 8D 05 ?? ?? ?? ?? 48 8D 15";

		// The handler's switch on the type byte, Lua's type minus 1 (client.dll 0x18009F719):
		//   lea eax, [rdi-1] / cmp eax, 10 / ja / lea rdx, [image base] / cdqe / mov ecx, [rdx+rax*4+table] / add rcx, rdx / jmp rcx
		constexpr const char* SwitchPattern = "8D 47 FF 83 F8 0A 0F 87 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 98 8B 8C 82";
		constexpr std::size_t SwitchBase = 15;
		constexpr std::size_t SwitchTable = 24;
		constexpr std::size_t HandlerReach = 0x400;
		constexpr int VectorCase = TypeVector - 1;
		// its Vector case: Vector v = {}; msg.ReadBitVec3Coord(v); push v (client.dll 0x18009F7AC)
		constexpr const char* VectorCasePattern =
			"48 8D 54 24 ?? 4C 89 7C 24 ?? 48 8B CE 44 89 7C 24 ?? E8 ?? ?? ?? ?? 48 8D 4C 24 ?? E8";
		constexpr std::size_t ReadCall = 18;
		constexpr std::size_t PushCall = 28;

		using SendFn = void (*)(void* self, void* entry, void* var, float interval, void* filter, bool force);
		using WriteVectorFn = void (*)(const float* value);
		using HandlerFn = void (*)(std::byte* message);
		using ReadVectorFn = void (*)(std::byte* message, float* value);
		using PushVectorFn = void (*)(const float* value);

		struct Received
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		struct State
		{
			std::vector<Detour> detours;
			SendFn send = nullptr;
			WriteVectorFn writeVector = nullptr;
			std::uintptr_t messageBuffer = 0;
			HandlerFn handler = nullptr;
			ReadVectorFn readVector = nullptr;
			PushVectorFn pushVector = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		thread_local bool sending = false;
		thread_local bool handling = false;
		thread_local std::optional<Received> received;

		/// Where a whole NUL-terminated string sits in the image
		std::vector<std::uintptr_t> FindStrings(const ModuleImage& image, std::string_view text)
		{
			std::string_view haystack(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			std::string terminated(1, '\0');
			terminated.append(text).push_back('\0');
			std::vector<std::uintptr_t> found;
			for (auto at = haystack.find(terminated); at != std::string_view::npos; at = haystack.find(terminated, at + 1))
				found.push_back(image.base + at + 1);
			return found;
		}

		/// A rel32 operand somewhere in the first bytes of code that points at target
		bool Refers(std::uintptr_t code, std::size_t reach, std::uintptr_t target)
		{
			for (std::size_t at = 0; at + 4 <= reach; ++at)
			{
				if (RelativeTarget(code + at) == target)
					return true;
			}
			return false;
		}

		std::expected<Signature, std::string> Parse(const char* pattern)
		{
			return Signature::Parse(pattern);
		}

		/// The doubles of the Lua Vector whose floats these are, while they're still them
		math::Vector3d ValueOf(const float* floats)
		{
			math::Vector3f narrow{floats[0], floats[1], floats[2]};
			auto* header = reinterpret_cast<const std::byte*>(floats) - InlineValueOffset;
			void* pointer = nullptr;
			std::memcpy(&pointer, header + ValueOffset, sizeof(pointer));
			if (pointer != floats || TypeOf(header) != TypeVector)
				return math::Vector3d(narrow);
			double doubles[3];
			std::memcpy(doubles, header + DoublesOffset, sizeof(doubles));
			math::Vector3d value{doubles[0], doubles[1], doubles[2]};
			if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || !mirror::SameBits(mirror::Narrow(value), narrow))
				return math::Vector3d(narrow);
			return value;
		}

		void SendHook(void* self, void* entry, void* var, float interval, void* filter, bool force)
		{
			bool outer = sending;
			sending = engine::WideOrigins();
			Current().send(self, entry, var, interval, filter, force);
			sending = outer;
		}

		void WriteVectorHook(const float* value)
		{
			auto& state = Current();
			auto* buffer = ReadAt<std::byte*>(state.messageBuffer);
			if (!sending || !buffer || !value)
				return state.writeVector(value);
			auto doubles = ValueOf(value);
			for (int axis = 0; axis < 3; ++axis)
				engine::WriteBits(buffer, std::bit_cast<std::uint64_t>(doubles[axis]), AxisBits);
		}

		void HandlerHook(std::byte* message)
		{
			bool outer = handling;
			handling = engine::WideOrigins();
			Current().handler(message);
			handling = outer;
			received.reset();
		}

		void ReadVectorHook(std::byte* message, float* value)
		{
			if (!handling || !message || !value)
				return Current().readVector(message, value);
			math::Vector3d doubles;
			for (int axis = 0; axis < 3; ++axis)
				doubles[axis] = std::bit_cast<double>(engine::ReadBits(message, AxisBits));
			auto floats = mirror::Narrow(doubles);
			value[0] = floats.x;
			value[1] = floats.y;
			value[2] = floats.z;
			received = Received{floats, doubles};
		}

		void PushVectorHook(const float* value)
		{
			Current().pushVector(value);
			if (!received || !value || !mirror::SameBits(math::Vector3f{value[0], value[1], value[2]}, received->floats))
				return;
			auto doubles = received->value;
			received.reset();
			const auto* api = LoadedApi();
			auto* L = client::ClientLuaState();
			if (!api || !L)
				return;
			if (auto vector = VectorRef::At(*api, L, -1))
				vector->Set(doubles);
		}

		template <class Fn>
		std::expected<void, std::string> Hook(std::uintptr_t target, Fn hook, Fn& original)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(hook));
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			Current().detours.push_back(std::move(*detour));
			return {};
		}

		std::expected<void, std::string> EnableAll()
		{
			for (auto& detour : Current().detours)
			{
				if (auto enabled = detour.Enable(); !enabled)
					return enabled;
			}
			return {};
		}
	}

	std::expected<NetworkedVarServerSites, std::string> NetworkedVarServerSites::Locate(const ModuleImage& image)
	{
		auto names = FindStrings(image, MessageName);
		auto errors = FindStrings(image, WriteVectorError);
		if (names.size() != 1 || errors.size() != 1)
			return std::unexpected("the NetworkedVar message's strings aren't there");
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		auto sendPattern = Parse(SendPattern);
		if (!sendPattern)
			return std::unexpected(sendPattern.error());
		std::optional<std::uintptr_t> send;
		for (auto at : sendPattern->FindAll(image.code))
		{
			if (!Refers(code + at, SendReach, names.front()))
				continue;
			if (send)
				return std::unexpected("more than one NetworkedVar sender");
			send = code + at;
		}
		if (!send)
			return std::unexpected("no NetworkedVar sender");

		auto writePattern = Parse(WriteVectorPattern);
		if (!writePattern)
			return std::unexpected(writePattern.error());
		std::optional<std::uintptr_t> write;
		for (auto at : writePattern->FindAll(image.code))
		{
			if (RelativeTarget(code + at + writePattern->Size()) != errors.front())
				continue;
			if (write)
				return std::unexpected("more than one WRITE_VEC3COORD");
			write = code + at;
		}
		if (!write)
			return std::unexpected("no WRITE_VEC3COORD");
		return NetworkedVarServerSites{.send = *send, .writeVector = *write, .messageBuffer = RelativeTarget(*write + WriteVectorBuffer)};
	}

	std::expected<NetworkedVarClientSites, std::string> NetworkedVarClientSites::Locate(const ModuleImage& image)
	{
		auto names = FindStrings(image, MessageName);
		if (names.size() != 1)
			return std::unexpected("the NetworkedVar message's name isn't there");
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		auto hookPattern = Parse(HookPattern);
		if (!hookPattern)
			return std::unexpected(hookPattern.error());
		std::optional<std::uintptr_t> handler;
		for (auto at : hookPattern->FindAll(image.code))
		{
			if (RelativeTarget(code + at + hookPattern->Size()) != names.front())
				continue;
			if (handler)
				return std::unexpected("NetworkedVar is hooked more than once");
			handler = RelativeTarget(code + at + 3);
		}
		if (!handler || *handler < code || *handler >= code + image.code.size())
			return std::unexpected("no NetworkedVar handler");

		auto switchPattern = Parse(SwitchPattern);
		if (!switchPattern)
			return std::unexpected(switchPattern.error());
		auto at = switchPattern->FindUnique({reinterpret_cast<const std::byte*>(*handler), HandlerReach});
		if (!at)
			return std::unexpected(std::format("the NetworkedVar handler's switch: {}", at.error()));
		auto switchAt = *handler + *at;
		if (RelativeTarget(switchAt + SwitchBase) != image.base)
			return std::unexpected("the NetworkedVar handler's switch isn't relative to the image");
		auto table = image.base + ReadAt<std::uint32_t>(switchAt + SwitchTable);
		auto vectorCase = image.base + ReadAt<std::uint32_t>(table + VectorCase * sizeof(std::uint32_t));

		auto casePattern = Parse(VectorCasePattern);
		if (!casePattern || !casePattern->MatchesStartOf({reinterpret_cast<const std::byte*>(vectorCase), casePattern->Size()}))
			return std::unexpected("the NetworkedVar handler's Vector case doesn't look as expected");
		auto read = CallTarget(vectorCase + ReadCall);
		auto push = CallTarget(vectorCase + PushCall);
		if (!read || !push)
			return std::unexpected("the NetworkedVar handler's Vector case doesn't call as expected");
		return NetworkedVarClientSites{.handler = *handler, .readVector = *read, .pushVector = *push};
	}

	std::expected<void, std::string> NetworkedVectorsServerPatch::Apply(const ModuleImage& image)
	{
		auto sites = NetworkedVarServerSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Current();
		state.messageBuffer = sites->messageBuffer;
		if (auto hooked = Hook(sites->send, &SendHook, state.send); !hooked)
			return hooked;
		if (auto hooked = Hook(sites->writeVector, &WriteVectorHook, state.writeVector); !hooked)
			return hooked;
		return EnableAll();
	}

	std::expected<void, std::string> NetworkedVectorsClientPatch::Apply(const ModuleImage& image)
	{
		auto sites = NetworkedVarClientSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Current();
		if (auto hooked = Hook(sites->handler, &HandlerHook, state.handler); !hooked)
			return hooked;
		if (auto hooked = Hook(sites->readVector, &ReadVectorHook, state.readVector); !hooked)
			return hooked;
		if (auto hooked = Hook(sites->pushVector, &PushVectorHook, state.pushVector); !hooked)
			return hooked;
		return EnableAll();
	}
}
