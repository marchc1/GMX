#include "gmx/server/datadesc.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <vector>

// typedescription_t, as the shipped x64 server.dll lays it out: fieldType at -8 from fieldName, fieldOffset at +8.
// MSVC fills tables that hold member function pointers at startup: `lea reg, "name"` then `mov [entry], reg`,
// and immediate stores for the type and offset

namespace gmx::server
{
	namespace
	{
		constexpr std::ptrdiff_t TypeFromName = -8;
		constexpr std::ptrdiff_t OffsetFromName = 8;

		struct Bytes
		{
			std::span<const std::byte> span;
			std::uintptr_t base = 0;

			std::uint8_t U8(std::size_t at) const { return static_cast<std::uint8_t>(span[at]); }

			std::int32_t I32(std::size_t at) const
			{
				std::int32_t value;
				std::memcpy(&value, span.data() + at, sizeof(value));
				return value;
			}

			std::uintptr_t U64(std::size_t at) const
			{
				std::uintptr_t value;
				std::memcpy(&value, span.data() + at, sizeof(value));
				return value;
			}

			std::uintptr_t Address(std::size_t at) const { return base + at; }

			/// rip + disp32 for a displacement at `at` in an instruction ending at `end`
			std::uintptr_t Target(std::size_t at, std::size_t end) const { return Address(end) + I32(at); }
		};

		Bytes CodeOf(const ModuleImage& image)
		{
			return {image.code, reinterpret_cast<std::uintptr_t>(image.code.data())};
		}

		Bytes ImageOf(const ModuleImage& image)
		{
			return {image.image, image.base};
		}

		std::optional<std::uintptr_t> FindName(const ModuleImage& image, std::string_view name)
		{
			std::string_view haystack(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			std::string terminated(name);
			terminated.push_back('\0');

			std::optional<std::uintptr_t> found;
			for (auto at = haystack.find(terminated); at != std::string_view::npos; at = haystack.find(terminated, at + 1))
			{
				if (at > 0 && haystack[at - 1] != '\0')
					continue;
				if (found)
					return std::nullopt;
				found = image.base + at;
			}
			return found;
		}

		bool IsRexW(std::uint8_t byte)
		{
			return (byte & 0xFB) == 0x48;
		}

		bool IsRipModRm(std::uint8_t byte)
		{
			return (byte & 0xC7) == 0x05;
		}

		int RegisterOf(std::uint8_t rex, std::uint8_t modrm)
		{
			return ((rex & 0x4) << 1) | ((modrm >> 3) & 0x7);
		}

		/// Entries `lea reg, name` then `mov [entry], reg` point at. Other stores can sit between the two
		std::vector<std::uintptr_t> FindInitializedEntries(const Bytes& code, std::uintptr_t name)
		{
			constexpr std::size_t Lea = 7;
			constexpr std::size_t Mov = 7;
			constexpr std::size_t Window = 48;

			std::vector<std::uintptr_t> entries;
			for (std::size_t at = 0; at + Lea + Window <= code.span.size(); ++at)
			{
				if (!IsRexW(code.U8(at)) || code.U8(at + 1) != 0x8D || !IsRipModRm(code.U8(at + 2)))
					continue;
				if (code.Target(at + 3, at + Lea) != name)
					continue;

				int reg = RegisterOf(code.U8(at), code.U8(at + 2));
				for (auto mov = at + Lea; mov + Mov <= at + Lea + Window; ++mov)
				{
					if (IsRexW(code.U8(mov)) && code.U8(mov + 1) == 0x89 && IsRipModRm(code.U8(mov + 2)) &&
						RegisterOf(code.U8(mov), code.U8(mov + 2)) == reg)
					{
						entries.push_back(code.Target(mov + 3, mov + Mov));
						break;
					}
				}
			}
			return entries;
		}

		/// Immediates `mov dword/qword [target], imm32` store
		std::vector<std::int32_t> FindImmediateStores(const Bytes& code, std::uintptr_t target)
		{
			std::vector<std::int32_t> values;
			for (std::size_t at = 0; at + 11 <= code.span.size(); ++at)
			{
				// after a REX.W byte it's the qword form, counted from there
				bool qwordForm = at > 0 && code.U8(at - 1) == 0x48;
				if (!qwordForm && code.U8(at) == 0xC7 && code.U8(at + 1) == 0x05 && code.Target(at + 2, at + 10) == target)
					values.push_back(code.I32(at + 6));
				else if (code.U8(at) == 0x48 && code.U8(at + 1) == 0xC7 && code.U8(at + 2) == 0x05 && code.Target(at + 3, at + 11) == target)
					values.push_back(code.I32(at + 7));
			}
			return values;
		}

		struct Entry
		{
			int type = 0;
			std::int32_t offset = 0;
		};

		std::vector<Entry> FromInitializers(const ModuleImage& image, std::uintptr_t name)
		{
			auto code = CodeOf(image);
			std::vector<Entry> entries;
			for (auto entry : FindInitializedEntries(code, name))
			{
				auto types = FindImmediateStores(code, entry + TypeFromName);
				auto offsets = FindImmediateStores(code, entry + OffsetFromName);
				if (types.size() <= 1 && offsets.size() == 1)
					entries.push_back({types.empty() ? static_cast<int>(FieldType::Unchecked) : types.front(), offsets.front()});
			}
			return entries;
		}

		std::vector<Entry> FromStaticTables(const ModuleImage& image, std::uintptr_t name)
		{
			auto bytes = ImageOf(image);
			std::vector<Entry> entries;
			for (std::size_t at = 8; at + 16 <= bytes.span.size(); at += 8)
			{
				if (bytes.U64(at) == name)
					entries.push_back({bytes.I32(at + TypeFromName), bytes.I32(at + OffsetFromName)});
			}
			return entries;
		}
	}

	std::expected<std::ptrdiff_t, std::string> FindDataDescOffset(const ModuleImage& image, std::string_view fieldName,
		FieldType type)
	{
		auto name = FindName(image, fieldName);
		if (!name)
			return std::unexpected(std::format("no unique string \"{}\"", fieldName));

		auto entries = FromInitializers(image, *name);
		auto statics = FromStaticTables(image, *name);
		entries.insert(entries.end(), statics.begin(), statics.end());
		if (type != FieldType::Unchecked)
			std::erase_if(entries, [type](const Entry& entry) { return entry.type != static_cast<int>(type); });

		if (entries.size() != 1)
			return std::unexpected(std::format("{} datadesc entries for {} of type {}, expected one", entries.size(),
				fieldName, static_cast<int>(type)));
		return entries.front().offset;
	}
}
