#include "gmx/lua/networked_vectors_patch.h"

#include "gmx/client/client_lua_patch.h"
#include "gmx/engine/bit_buffer.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/lua/lua_api.h"
#include "gmx/lua/networked_vectors_sites.h"
#include "gmx/lua/userdata.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"

#include <algorithm>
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

		// How far into the sender it names the message, and into the handler its switch is
		constexpr std::size_t SendReach = 0x100;
		constexpr std::string_view WriteVectorError = "WriteVec3Coord called with no active message\n";
		constexpr std::size_t HandlerReach = 0x400;
		/// The handler's switch case for a Vector
		constexpr int VectorCase = TypeVector - 1;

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

		/// Where a whole NUL-terminated string sits in the image. Without one, where it ends a longer string: GCC's
		/// linker keeps "NetworkedVar" only as the tail of "SetNetworkedVar" and "GetNetworkedVar"
		std::vector<std::uintptr_t> FindStrings(const ModuleImage& image, std::string_view text)
		{
			std::string_view haystack(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			std::string terminated(1, '\0');
			terminated.append(text).push_back('\0');
			std::vector<std::uintptr_t> found;
			for (auto at = haystack.find(terminated); at != std::string_view::npos; at = haystack.find(terminated, at + 1))
				found.push_back(image.base + at + 1);
			if (!found.empty())
				return found;
			auto tail = std::string_view(terminated).substr(1);
			for (auto at = haystack.find(tail); at != std::string_view::npos; at = haystack.find(tail, at + 1))
				found.push_back(image.base + at);
			return found;
		}

		/// A rel32 operand somewhere in the first bytes of code that points at any of targets
		bool RefersAny(std::uintptr_t code, std::size_t reach, const std::vector<std::uintptr_t>& targets)
		{
			for (std::size_t at = 0; at + 4 <= reach; ++at)
			{
				if (std::ranges::find(targets, RelativeTarget(code + at)) != targets.end())
					return true;
			}
			return false;
		}

		std::expected<Signature, std::string> Parse(const Value<std::string_view>& pattern)
		{
			auto text = pattern.Get();
			if (!text)
				return std::unexpected(text.error());
			auto parsed = Signature::Parse(*text);
			if (!parsed)
				return std::unexpected(std::format("{}: {}", pattern.Name(), parsed.error()));
			return parsed;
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
#if defined(_WIN32)
			auto* L = client::ClientLuaState();
#else
			// no game client on Linux: only the server patch is installed there
			lua_State* L = nullptr;
#endif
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

		/// The detours from first on: the game has the server's and the client's
		std::expected<void, std::string> EnableFrom(std::size_t first)
		{
			auto& detours = Current().detours;
			for (auto i = first; i < detours.size(); ++i)
			{
				if (auto enabled = detours[i].Enable(); !enabled)
					return enabled;
			}
			return {};
		}
	}

	std::expected<NetworkedVarServerSites, std::string> NetworkedVarServerSites::Locate(const ModuleImage& image)
	{
		auto names = FindStrings(image, MessageName);
		auto errors = FindStrings(image, WriteVectorError);
		// the name can be the tail of more than one longer string (FindStrings): the sender refers to one of them
		if (names.empty() || errors.size() != 1)
			return std::unexpected("the NetworkedVar message's strings aren't there");
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		auto sendPattern = Parse(sites::NetworkedVarSend);
		if (!sendPattern)
			return std::unexpected(sendPattern.error());
		std::optional<std::uintptr_t> send;
		for (auto at : sendPattern->FindAll(image.code))
		{
			if (!RefersAny(code + at, SendReach, names))
				continue;
			if (send)
				return std::unexpected("more than one NetworkedVar sender");
			send = code + at;
		}
		if (!send)
			return std::unexpected("no NetworkedVar sender");

		auto writePattern = Parse(sites::WriteVec3Coord);
		if (!writePattern)
			return std::unexpected(writePattern.error());
		std::optional<std::uintptr_t> write;
		for (auto at : writePattern->FindAll(image.code))
		{
			auto error = writePattern->Read(code + at, "error");
			if (!error || static_cast<std::uintptr_t>(*error) != errors.front())
				continue;
			if (write)
				return std::unexpected("more than one WRITE_VEC3COORD");
			write = code + at;
		}
		if (!write)
			return std::unexpected("no WRITE_VEC3COORD");
		auto buffer = writePattern->Read(*write, "buffer");
		if (!buffer)
			return std::unexpected(buffer.error());
		return NetworkedVarServerSites{.send = *send, .writeVector = *write, .messageBuffer = static_cast<std::uintptr_t>(*buffer)};
	}

	std::expected<NetworkedVarClientSites, std::string> NetworkedVarClientSites::Locate(const ModuleImage& image)
	{
		auto names = FindStrings(image, MessageName);
		if (names.size() != 1)
			return std::unexpected("the NetworkedVar message's name isn't there");
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		auto hookPattern = Parse(sites::HookNetworkedVar);
		if (!hookPattern)
			return std::unexpected(hookPattern.error());
		std::optional<std::uintptr_t> handler;
		for (auto at : hookPattern->FindAll(image.code))
		{
			auto name = hookPattern->Read(code + at, "name");
			if (!name || static_cast<std::uintptr_t>(*name) != names.front())
				continue;
			if (handler)
				return std::unexpected("NetworkedVar is hooked more than once");
			auto hooked = hookPattern->Read(code + at, "handler");
			if (!hooked)
				return std::unexpected(hooked.error());
			handler = static_cast<std::uintptr_t>(*hooked);
		}
		if (!handler || *handler < code || *handler >= code + image.code.size())
			return std::unexpected("no NetworkedVar handler");

		auto switchAt = sites::NetworkedVarSwitch.ResolveIn({reinterpret_cast<const std::byte*>(*handler), HandlerReach});
		if (!switchAt)
			return std::unexpected(switchAt.error());
		auto base = switchAt->Capture<std::uintptr_t>("base");
		auto tableOffset = switchAt->Capture<std::uint32_t>("table");
		if (!base || !tableOffset)
			return std::unexpected(!base ? base.error() : tableOffset.error());
		if (*base != image.base)
			return std::unexpected("the NetworkedVar handler's switch isn't relative to the image");
		auto table = image.base + *tableOffset;
		auto vectorCase = image.base + ReadAt<std::uint32_t>(table + VectorCase * sizeof(std::uint32_t));

		auto caseAt = sites::NetworkedVarVectorCase.ResolveAt(vectorCase);
		if (!caseAt)
			return std::unexpected(caseAt.error());
		auto read = caseAt->Capture<std::uintptr_t>("read");
		auto push = caseAt->Capture<std::uintptr_t>("push");
		if (!read || !push)
			return std::unexpected("the NetworkedVar handler's Vector case doesn't call as expected");
		return NetworkedVarClientSites{.handler = *handler, .readVector = *read, .pushVector = *push};
	}

	std::expected<void, std::string> NetworkedVectorsServerPatch::Apply(const ModuleImage& image)
	{
		auto found = NetworkedVarServerSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto& state = Current();
		state.messageBuffer = found->messageBuffer;
		auto first = state.detours.size();
		if (auto hooked = Hook(found->send, &SendHook, state.send); !hooked)
			return hooked;
		if (auto hooked = Hook(found->writeVector, &WriteVectorHook, state.writeVector); !hooked)
			return hooked;
		return EnableFrom(first);
	}

	std::expected<void, std::string> NetworkedVectorsClientPatch::Apply(const ModuleImage& image)
	{
		auto found = NetworkedVarClientSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto& state = Current();
		auto first = state.detours.size();
		if (auto hooked = Hook(found->handler, &HandlerHook, state.handler); !hooked)
			return hooked;
		if (auto hooked = Hook(found->readVector, &ReadVectorHook, state.readVector); !hooked)
			return hooked;
		if (auto hooked = Hook(found->pushVector, &PushVectorHook, state.pushVector); !hooked)
			return hooked;
		return EnableFrom(first);
	}
}
