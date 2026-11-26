#include "gmx/engine/origin_encoding_patch.h"

#include "gmx/activation.h"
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
		constexpr std::string_view RowNames[] = {"DPT_Vector", "DPT_Float"};
		enum Row
		{
			VectorRow = 0,
			FloatRow = 1,
		};

		// SendProp: its name, its flags
		constexpr std::ptrdiff_t PropName = 0x48;
		constexpr std::ptrdiff_t PropFlags = 0x54;
		constexpr std::uint32_t FlagNormal = 1u << 5;
		/// Where the prop's value is in the struct it's sent from
		constexpr std::ptrdiff_t PropOffset = 0x70;

		/// What a prop is to GMX. Stock props keep stock encoding
		enum class Kind : std::int8_t
		{
			Stock,
			/// An entity's m_vecOrigin, world unless parented
			EntityOrigin,
			/// A world position: effects, beams, ragdoll bones
			Position,
			/// One axis of a world position sent as three floats
			Axis0,
			Axis1,
			Axis2,
		};

		constexpr std::string_view EntityOriginName = "m_vecOrigin";
		constexpr std::string_view PositionNames[] = {"m_vecStart", "m_vecEnd", "m_vecStartPoint", "m_vecEndPoint", "m_vecPos", "m_vStart"};
		constexpr std::string_view PositionPrefixes[] = {"m_ragPos["};
		constexpr std::string_view AxisPrefixes[] = {"m_vOrigin[", "m_vStart[", "m_vecOrigin["};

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
		/// Server doubles for positions it sent lately, by their floats
		constexpr std::size_t RecentDoubles = 64;

		using EncodeFn = void (*)(const std::byte* object, const float* value, const std::byte* prop, std::byte* out, int objectId);
		using DecodeFn = void (*)(std::byte* info);
		using CompareFn = int (*)(const std::byte* prop, std::byte* first, std::byte* second);
		using IsZeroFn = bool (*)(const std::byte* prop, std::byte* in);
		using SkipFn = void (*)(const std::byte* prop, std::byte* in);
		using ProxyFn = void (*)(std::byte* info, void* object, void* field);

		struct Originals
		{
			EncodeFn encode = nullptr;
			DecodeFn decode = nullptr;
			CompareFn compare = nullptr;
			IsZeroFn isZero = nullptr;
			SkipFn skip = nullptr;
		};

		struct State
		{
			std::atomic<bool> wide = false;
			std::atomic<OriginProvider> provider = nullptr;
			std::array<Originals, 2> rows;
			std::mutex mutex;
			std::unordered_map<const std::byte*, Kind> props;
			std::unordered_map<int, ReceivedOrigin> received;
			std::array<std::pair<math::Vector3f, math::Vector3d>, RecentDoubles> recent{};
			std::atomic<FieldProvider> fieldProvider = nullptr;
			std::size_t nextRecent = 0;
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

		bool StartsWith(std::string_view text, std::string_view prefix)
		{
			return text.substr(0, prefix.size()) == prefix;
		}

		Kind Classify(const std::byte* prop, Row row)
		{
			auto* text = At<const char*>(prop, PropName);
			if (!text || (At<std::uint32_t>(prop, PropFlags) & FlagNormal))
				return Kind::Stock;
			std::string_view name(text);
			if (row == VectorRow)
			{
				if (name == EntityOriginName)
					return Kind::EntityOrigin;
				for (auto position : PositionNames)
				{
					if (name == position)
						return Kind::Position;
				}
				for (auto prefix : PositionPrefixes)
				{
					if (StartsWith(name, prefix))
						return Kind::Position;
				}
				return Kind::Stock;
			}
			for (auto prefix : AxisPrefixes)
			{
				if (StartsWith(name, prefix) && name.size() == prefix.size() + 2 && name.back() == ']' && name[prefix.size()] >= '0' &&
					name[prefix.size()] <= '2')
					return static_cast<Kind>(static_cast<int>(Kind::Axis0) + (name[prefix.size()] - '0'));
			}
			return Kind::Stock;
		}

		/// What GMX makes of a prop, while wide
		Kind KindOf(const std::byte* prop, Row row)
		{
			auto& state = Current();
			if (!state.wide || !prop)
				return Kind::Stock;
			std::scoped_lock lock(state.mutex);
			auto [found, added] = state.props.try_emplace(prop, Kind::Stock);
			if (added)
				found->second = Classify(prop, row);
			return found->second;
		}

		int AxisOf(Kind kind)
		{
			return static_cast<int>(kind) - static_cast<int>(Kind::Axis0);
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

		constexpr int Axes(Row row)
		{
			return row == VectorRow ? 3 : 1;
		}

		SentOrigin ReadWide(std::byte* in, int axes)
		{
			SentOrigin sent;
			sent.world = ReadBits(in, 1) != 0;
			for (int axis = 0; axis < axes; ++axis)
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

		/// The double a recent position was, by its floats
		std::optional<math::Vector3d> Recent(State& state, const math::Vector3f& floats)
		{
			std::scoped_lock lock(state.mutex);
			for (std::size_t i = 0; i < RecentDoubles; ++i)
			{
				const auto& [kept, sent] = state.recent[(state.nextRecent + RecentDoubles - 1 - i) % RecentDoubles];
				if (!(sent == math::Vector3d{}) && mirror::SameBits(kept, floats))
					return sent;
			}
			return std::nullopt;
		}

		/// A position the server worked out: in a frame its floats are relative to it, else maybe one it kept
		math::Vector3d Sent(const math::Vector3f& floats)
		{
			if (auto frame = FrameOrigin())
				return math::Vector3d(floats) + *frame;
			return Recent(Current(), floats).value_or(math::Vector3d(floats));
		}

		/// One axis of a position sent as floats: the whole vector is in the struct, the axis's float at the prop's offset
		double SentAxis(const std::byte* object, const std::byte* prop, float value, int axis)
		{
			if (auto frame = FrameOrigin())
				return static_cast<double>(value) + (*frame)[axis];
			if (!object)
				return value;
			const auto* field = object + At<int>(prop, PropOffset);
			math::Vector3f floats;
			std::memcpy(&floats, field - axis * static_cast<std::ptrdiff_t>(sizeof(float)), sizeof(floats));
			const float mine[3] = {floats.x, floats.y, floats.z};
			if (!mirror::SameBits(mine[axis], value))
				return value;
			return Sent(floats)[axis];
		}

		/// What the server module has the double of for a position prop
		std::optional<math::Vector3d> FieldDouble(const std::byte* object, const std::byte* prop, const math::Vector3f& floats)
		{
			auto provider = Current().fieldProvider.load();
			auto* name = At<const char*>(prop, PropName);
			if (!provider || !object || !name)
				return std::nullopt;
			return provider(object, name, floats);
		}

		template <Row R>
		void EncodeHook(const std::byte* object, const float* value, const std::byte* prop, std::byte* out, int objectId)
		{
			auto& state = Current();
			auto kind = KindOf(prop, R);
			if (kind == Kind::Stock)
				return state.rows[R].encode(object, value, prop, out, objectId);
			if constexpr (R == FloatRow)
			{
				WriteBits(out, 1, 1);
				WriteBits(out, std::bit_cast<std::uint64_t>(SentAxis(object, prop, value[0], AxisOf(kind))), AxisBits);
				return;
			}
			math::Vector3f floats{value[0], value[1], value[2]};
			std::optional<SentOrigin> sent;
			if (auto provider = state.provider.load(); provider && kind == Kind::EntityOrigin && objectId >= 0)
				sent = provider(objectId, floats);
			if (!sent && kind == Kind::Position && !FrameOrigin())
			{
				if (auto field = FieldDouble(object, prop, floats))
					sent = SentOrigin{.value = *field};
			}
			if (!sent)
				sent = SentOrigin{.value = Sent(floats)};
			WriteBits(out, sent->world ? 1 : 0, 1);
			for (int axis = 0; axis < 3; ++axis)
				WriteBits(out, std::bit_cast<std::uint64_t>(sent->value[axis]), AxisBits);
		}

		void Received(State& state, std::byte* info, const SentOrigin& sent, const math::Vector3f& floats)
		{
			std::scoped_lock lock(state.mutex);
			int index = At<int>(info, DecodeObjectId);
			bool first = !state.received.contains(index);
			auto field = At<std::byte*>(info, DecodeData) - At<std::byte*>(info, DecodeStruct);
			state.received[index] = {floats, sent.value, sent.world, field};
			static int logged = 0;
			const auto& value = sent.value;
			if (first && logged < 32 && std::max({std::abs(value.x), std::abs(value.y)}) > 1.0e6)
			{
				++logged;
				Log::Info("received entity {} at {:.6f} {:.6f} {:.6f}", index, value.x, value.y, value.z);
			}
		}

		template <Row R>
		void DecodeHook(std::byte* info)
		{
			auto& state = Current();
			auto kind = KindOf(At<const std::byte*>(info, DecodeSendProp), R);
			if (kind == Kind::Stock)
				return state.rows[R].decode(info);
			auto* in = At<std::byte*>(info, DecodeIn);
			if constexpr (R == FloatRow)
			{
				auto sent = ReadWide(in, 1);
				int axis = AxisOf(kind);
				auto frame = ClientFrame();
				double value = sent.value[0] - (sent.world && frame ? (*frame)[axis] : 0.0);
				float narrowed = mirror::Narrow(value);
				std::memcpy(info + DecodeValue, &narrowed, sizeof(narrowed));
			}
			else
			{
				auto sent = ReadWide(in, 3);
				auto floats = InClientFrame(sent);
				std::memcpy(info + DecodeValue, &floats, sizeof(floats));
				if (kind == Kind::EntityOrigin && At<int>(info, DecodeObjectId) >= 0)
					Received(state, info, sent, floats);
			}
			auto* recvProp = At<std::byte*>(info, DecodeRecvProp);
			if (recvProp)
				At<ProxyFn>(recvProp, RecvPropProxy)(info, At<void*>(info, DecodeStruct), At<void*>(info, DecodeData));
		}

		template <Row R>
		int CompareHook(const std::byte* prop, std::byte* first, std::byte* second)
		{
			auto& state = Current();
			if (KindOf(prop, R) == Kind::Stock)
				return state.rows[R].compare(prop, first, second);
			bool differ = ReadBits(first, 1) != ReadBits(second, 1);
			for (int axis = 0; axis < Axes(R); ++axis)
				differ |= ReadBits(first, AxisBits) != ReadBits(second, AxisBits);
			return differ ? 1 : 0;
		}

		template <Row R>
		bool IsEncodedZeroHook(const std::byte* prop, std::byte* in)
		{
			auto& state = Current();
			if (KindOf(prop, R) == Kind::Stock)
				return state.rows[R].isZero(prop, in);
			auto value = ReadWide(in, Axes(R)).value;
			return value[0] == 0.0 && value[1] == 0.0 && value[2] == 0.0;
		}

		template <Row R>
		void SkipHook(const std::byte* prop, std::byte* in)
		{
			auto& state = Current();
			if (KindOf(prop, R) == Kind::Stock)
				return state.rows[R].skip(prop, in);
			ReadWide(in, Axes(R));
		}

		/// The row whose GetTypeNameString gives typeName: `lea rax, name` then `ret`
		std::expected<void**, std::string> FindRow(const ModuleImage& image, std::string_view typeName)
		{
			std::string_view whole(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			auto needle = std::string(typeName) + '\0';
			auto nameAt = whole.find(needle);
			while (nameAt != std::string_view::npos && nameAt > 0 && whole[nameAt - 1] != '\0')
				nameAt = whole.find(needle, nameAt + 1);
			if (nameAt == std::string_view::npos)
				return std::unexpected(std::format("no {} name", typeName));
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
				return std::unexpected(std::format("no GetTypeNameString for {}", typeName));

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
			return std::unexpected(std::format("no g_PropTypeFns row for {}", typeName));
		}

		template <Row R>
		std::expected<void, std::string> Swap(const ModuleImage& image)
		{
			auto row = FindRow(image, RowNames[R]);
			if (!row)
				return std::unexpected(row.error());
			auto& originals = Current().rows[R];
			void** functions = *row;
			originals.encode = reinterpret_cast<EncodeFn>(functions[Encode]);
			originals.decode = reinterpret_cast<DecodeFn>(functions[Decode]);
			originals.compare = reinterpret_cast<CompareFn>(functions[CompareDeltas]);
			originals.isZero = reinterpret_cast<IsZeroFn>(functions[IsEncodedZero]);
			originals.skip = reinterpret_cast<SkipFn>(functions[SkipProp]);
			// g_PropTypeFns is in .data: written in place, and put back while GMX is off
			OnGmxSwitch([functions, originals](bool on) {
				functions[Encode] = on ? reinterpret_cast<void*>(&EncodeHook<R>) : reinterpret_cast<void*>(originals.encode);
				functions[Decode] = on ? reinterpret_cast<void*>(&DecodeHook<R>) : reinterpret_cast<void*>(originals.decode);
				functions[CompareDeltas] = on ? reinterpret_cast<void*>(&CompareHook<R>) : reinterpret_cast<void*>(originals.compare);
				functions[IsEncodedZero] = on ? reinterpret_cast<void*>(&IsEncodedZeroHook<R>) : reinterpret_cast<void*>(originals.isZero);
				functions[SkipProp] = on ? reinterpret_cast<void*>(&SkipHook<R>) : reinterpret_cast<void*>(originals.skip);
			});
			return {};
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
		// a new connection's send props can land where another's were
		std::scoped_lock lock(state.mutex);
		state.props.clear();
		if (!wide)
			state.received.clear();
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

	void ForgetReceived()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.received.clear();
		state.props.clear();
	}

	void NoteSentDouble(const math::Vector3d& value)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.recent[state.nextRecent++ % RecentDoubles] = {mirror::Narrow(value), value};
	}

	void SetFieldProvider(FieldProvider provider)
	{
		Current().fieldProvider = provider;
	}

	std::expected<void, std::string> OriginEncodingPatch::Apply(const ModuleImage& image)
	{
		// both found before either is changed
		auto vectors = FindRow(image, RowNames[VectorRow]);
		if (!vectors)
			return std::unexpected(vectors.error());
		auto floats = FindRow(image, RowNames[FloatRow]);
		if (!floats)
			return std::unexpected(floats.error());
		if (auto swapped = Swap<VectorRow>(image); !swapped)
			return swapped;
		if (auto swapped = Swap<FloatRow>(image); !swapped)
			return swapped;
		// a level's doubles aren't the next one's
		OnGmxSwitch([](bool) {
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			state.recent = {};
			state.props.clear();
		});
		return {};
	}
}
