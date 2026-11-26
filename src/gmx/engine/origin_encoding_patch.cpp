#include "gmx/engine/origin_encoding_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/log.h"
#include "gmx/mirror/mirror.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <bit>
#include <cstring>
#include <format>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace gmx::engine
{
	namespace
	{
		// g_PropTypeFns, one row per SendPropType: Encode, Decode, CompareDeltas, FastCopy, GetTypeNameString, IsZero,
		// DecodeZero, IsEncodedZero, SkipProp
		constexpr int RowFunctions = 9;
		enum Function
		{
			Encode = 0,
			Decode = 1,
			CompareDeltas = 2,
			TypeName = 4,
			IsEncodedZero = 7,
			SkipProp = 8,
		};
		constexpr std::string_view VectorTypeName = "DPT_Vector";

		// SendProp: its name, its flags
		constexpr std::ptrdiff_t PropName = 0x48;
		constexpr std::ptrdiff_t PropFlags = 0x54;
		constexpr std::uint32_t FlagNormal = 1u << 5;
		constexpr std::string_view WideProp = "m_vecOrigin";

		// DecodeInfo: CRecvProxyData (receive prop, value, element, object id), then struct, data, send prop, bits in
		constexpr std::ptrdiff_t DecodeRecvProp = 0x0;
		constexpr std::ptrdiff_t DecodeValue = 0x8;
		constexpr std::ptrdiff_t DecodeObjectId = 0x24;
		constexpr std::ptrdiff_t DecodeStruct = 0x28;
		constexpr std::ptrdiff_t DecodeData = 0x30;
		constexpr std::ptrdiff_t DecodeSendProp = 0x38;
		constexpr std::ptrdiff_t DecodeIn = 0x40;
		// RecvProp: its proxy
		constexpr std::ptrdiff_t RecvPropProxy = 0x30;

		// bf_write and bf_read: data, bytes, bits, current bit, overflowed
		constexpr std::ptrdiff_t BufferData = 0x0;
		constexpr std::ptrdiff_t BufferBits = 0xC;
		constexpr std::ptrdiff_t BufferCurrent = 0x10;
		constexpr std::ptrdiff_t BufferOverflow = 0x14;

		constexpr int AxisBits = 64;

		using EncodeFn = void (*)(const std::byte* object, const float* value, const std::byte* prop, std::byte* out, int objectId);
		using DecodeFn = void (*)(std::byte* info);
		using CompareFn = int (*)(const std::byte* prop, std::byte* first, std::byte* second);
		using IsZeroFn = bool (*)(const std::byte* prop, std::byte* in);
		using SkipFn = void (*)(const std::byte* prop, std::byte* in);
		using ProxyFn = void (*)(std::byte* info, void* object, void* field);

		struct State
		{
			std::atomic<bool> wide = false;
			std::atomic<OriginProvider> provider = nullptr;
			EncodeFn encode = nullptr;
			DecodeFn decode = nullptr;
			CompareFn compare = nullptr;
			IsZeroFn isZero = nullptr;
			SkipFn skip = nullptr;
			std::mutex mutex;
			std::unordered_map<const std::byte*, bool> props;
			std::unordered_map<int, ReceivedOrigin> received;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T& At(std::byte* base, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(base + offset);
		}

		template <class T>
		T At(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(value));
			return value;
		}

		/// An m_vecOrigin that's a position, while wide
		bool Widened(const std::byte* prop)
		{
			auto& state = Current();
			if (!state.wide || !prop)
				return false;
			std::scoped_lock lock(state.mutex);
			auto [found, added] = state.props.try_emplace(prop, false);
			if (added)
			{
				auto* name = At<const char*>(prop, PropName);
				found->second = name && WideProp == name && !(At<std::uint32_t>(prop, PropFlags) & FlagNormal);
			}
			return found->second;
		}

		/// Fails like the engine does: past the end, the buffer overflows and stays at its end
		bool Room(std::byte* buffer, int bits)
		{
			auto& current = At<int>(buffer, BufferCurrent);
			if (current < 0 || current + bits > At<int>(buffer, BufferBits))
			{
				current = At<int>(buffer, BufferBits);
				At<bool>(buffer, BufferOverflow) = true;
				return false;
			}
			return true;
		}

		/// Bits go least significant first, as bf_write lays them out in its little endian words
		void WriteBits(std::byte* out, std::uint64_t value, int bits)
		{
			if (!Room(out, bits))
				return;
			auto* data = At<std::uint8_t*>(out, BufferData);
			auto& current = At<int>(out, BufferCurrent);
			for (int i = 0; i < bits; ++i, ++current)
			{
				std::uint8_t mask = static_cast<std::uint8_t>(1u << (current & 7));
				if ((value >> i) & 1)
					data[current >> 3] |= mask;
				else
					data[current >> 3] &= static_cast<std::uint8_t>(~mask);
			}
		}

		std::uint64_t ReadBits(std::byte* in, int bits)
		{
			if (!Room(in, bits))
				return 0;
			const auto* data = At<const std::uint8_t*>(in, BufferData);
			auto& current = At<int>(in, BufferCurrent);
			std::uint64_t value = 0;
			for (int i = 0; i < bits; ++i, ++current)
				value |= static_cast<std::uint64_t>((data[current >> 3] >> (current & 7)) & 1) << i;
			return value;
		}

		SentOrigin ReadWide(std::byte* in)
		{
			SentOrigin sent;
			sent.world = ReadBits(in, 1) != 0;
			for (int axis = 0; axis < 3; ++axis)
				sent.value[axis] = std::bit_cast<double>(ReadBits(in, AxisBits));
			return sent;
		}

		math::Vector3f InClientFrame(const SentOrigin& sent)
		{
			auto frame = ClientFrame();
			if (!sent.world || !frame)
				return mirror::Narrow(sent.value);
			return mirror::Narrow(sent.value - *frame);
		}

		void EncodeHook(const std::byte* object, const float* value, const std::byte* prop, std::byte* out, int objectId)
		{
			auto& state = Current();
			if (!Widened(prop))
				return state.encode(object, value, prop, out, objectId);
			math::Vector3f floats{value[0], value[1], value[2]};
			SentOrigin sent{.value = math::Vector3d(floats)};
			if (auto provider = state.provider.load())
				sent = provider(objectId, floats);
			WriteBits(out, sent.world ? 1 : 0, 1);
			for (int axis = 0; axis < 3; ++axis)
				WriteBits(out, std::bit_cast<std::uint64_t>(sent.value[axis]), AxisBits);
		}

		void DecodeHook(std::byte* info)
		{
			auto& state = Current();
			if (!Widened(At<const std::byte*>(info, DecodeSendProp)))
				return state.decode(info);
			auto sent = ReadWide(At<std::byte*>(info, DecodeIn));
			auto floats = InClientFrame(sent);
			const auto& value = sent.value;
			std::memcpy(info + DecodeValue, &floats, sizeof(floats));
			{
				std::scoped_lock lock(state.mutex);
				int index = At<int>(info, DecodeObjectId);
				bool first = !state.received.contains(index);
				auto field = At<std::byte*>(info, DecodeData) - At<std::byte*>(info, DecodeStruct);
				state.received[index] = {floats, value, sent.world, field};
				static int logged = 0;
				if (first && logged < 32 && std::max({std::abs(value.x), std::abs(value.y)}) > 1.0e6)
				{
					++logged;
					Log::Info("received entity {} at {:.6f} {:.6f} {:.6f}", index, value.x, value.y, value.z);
				}
			}
			auto* recvProp = At<std::byte*>(info, DecodeRecvProp);
			if (recvProp)
				At<ProxyFn>(recvProp, RecvPropProxy)(info, At<void*>(info, DecodeStruct), At<void*>(info, DecodeData));
		}

		int CompareHook(const std::byte* prop, std::byte* first, std::byte* second)
		{
			auto& state = Current();
			if (!Widened(prop))
				return state.compare(prop, first, second);
			bool differ = ReadBits(first, 1) != ReadBits(second, 1);
			for (int axis = 0; axis < 3; ++axis)
				differ |= ReadBits(first, AxisBits) != ReadBits(second, AxisBits);
			return differ ? 1 : 0;
		}

		bool IsEncodedZeroHook(const std::byte* prop, std::byte* in)
		{
			auto& state = Current();
			if (!Widened(prop))
				return state.isZero(prop, in);
			auto value = ReadWide(in).value;
			return value[0] == 0.0 && value[1] == 0.0 && value[2] == 0.0;
		}

		void SkipHook(const std::byte* prop, std::byte* in)
		{
			auto& state = Current();
			if (!Widened(prop))
				return state.skip(prop, in);
			ReadWide(in);
		}

		/// The row whose GetTypeNameString gives "DPT_Vector": `lea rax, name` then `ret`
		std::expected<void**, std::string> FindVectorRow(const ModuleImage& image)
		{
			std::string_view whole(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			auto nameAt = whole.find(std::string(VectorTypeName) + '\0');
			while (nameAt != std::string_view::npos && nameAt > 0 && whole[nameAt - 1] != '\0')
				nameAt = whole.find(std::string(VectorTypeName) + '\0', nameAt + 1);
			if (nameAt == std::string_view::npos)
				return std::unexpected("no DPT_Vector name");
			auto name = image.base + nameAt;

			const auto* code = reinterpret_cast<const std::uint8_t*>(image.code.data());
			auto codeBase = reinterpret_cast<std::uintptr_t>(image.code.data());
			std::uintptr_t nameFunction = 0;
			for (std::size_t at = 0; at + 8 <= image.code.size(); ++at)
			{
				if (code[at] != 0x48 || code[at + 1] != 0x8D || code[at + 2] != 0x05 || code[at + 7] != 0xC3)
					continue;
				std::int32_t displacement;
				std::memcpy(&displacement, code + at + 3, sizeof(displacement));
				if (codeBase + at + 7 + displacement == name)
				{
					nameFunction = codeBase + at;
					break;
				}
			}
			if (!nameFunction)
				return std::unexpected("no GetTypeNameString for DPT_Vector");

			auto* words = reinterpret_cast<const std::uintptr_t*>(image.image.data());
			auto count = image.image.size() / sizeof(std::uintptr_t);
			for (std::size_t i = TypeName; i + RowFunctions - TypeName <= count; ++i)
			{
				if (words[i] != nameFunction)
					continue;
				auto** row = reinterpret_cast<void**>(image.base + (i - TypeName) * sizeof(std::uintptr_t));
				bool allCode = true;
				for (int f = 0; f < RowFunctions; ++f)
				{
					auto address = reinterpret_cast<std::uintptr_t>(row[f]);
					allCode = allCode && address >= codeBase && address < codeBase + image.code.size();
				}
				if (allCode)
					return row;
			}
			return std::unexpected("no g_PropTypeFns row for DPT_Vector");
		}
	}

	void SetOriginProvider(OriginProvider provider)
	{
		Current().provider = provider;
	}

	void SetWideOrigins(bool wide)
	{
		auto& state = Current();
		if (state.wide.exchange(wide) != wide)
			Log::Info("origins go {}", wide ? "wide, as doubles" : "stock");
		if (!wide)
		{
			std::scoped_lock lock(state.mutex);
			state.received.clear();
		}
	}

	bool WideOrigins()
	{
		return Current().wide;
	}

	std::optional<ReceivedOrigin> LastReceivedOrigin(int entityIndex)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		auto found = state.received.find(entityIndex);
		if (found == state.received.end())
			return std::nullopt;
		return found->second;
	}

	void RenarrowReceived()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		for (auto& [index, received] : state.received)
			received.floats = InClientFrame({received.value, received.world});
	}

	std::expected<void, std::string> OriginEncodingPatch::Apply(const ModuleImage& image)
	{
		auto row = FindVectorRow(image);
		if (!row)
			return std::unexpected(row.error());
		auto& state = Current();
		void** functions = *row;
		state.encode = reinterpret_cast<EncodeFn>(functions[Encode]);
		state.decode = reinterpret_cast<DecodeFn>(functions[Decode]);
		state.compare = reinterpret_cast<CompareFn>(functions[CompareDeltas]);
		state.isZero = reinterpret_cast<IsZeroFn>(functions[IsEncodedZero]);
		state.skip = reinterpret_cast<SkipFn>(functions[SkipProp]);
		// g_PropTypeFns is in .data: written in place
		functions[Encode] = reinterpret_cast<void*>(&EncodeHook);
		functions[Decode] = reinterpret_cast<void*>(&DecodeHook);
		functions[CompareDeltas] = reinterpret_cast<void*>(&CompareHook);
		functions[IsEncodedZero] = reinterpret_cast<void*>(&IsEncodedZeroHook);
		functions[SkipProp] = reinterpret_cast<void*>(&SkipHook);
		return {};
	}
}
