#include "gmx/world/pakfile.h"

#include "gmxbsp/lzma.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>

namespace gmx::world
{
	namespace
	{
		constexpr std::uint32_t EndSignature = 0x06054b50;
		constexpr std::uint32_t CentralSignature = 0x02014b50;
		constexpr std::uint32_t LocalSignature = 0x04034b50;
		constexpr std::size_t EndSize = 22;
		constexpr std::size_t CentralSize = 46;
		constexpr std::size_t LocalSize = 30;
		constexpr std::size_t MaxComment = 0xffff;

		constexpr std::uint16_t Stored = 0;
		constexpr std::uint16_t Lzma = 14;
		// version (2 bytes), properties size (2 bytes), then the properties
		constexpr std::size_t LzmaHeaderSize = 4;
		constexpr std::size_t LzmaPropertiesSize = 5;

		std::uint16_t U16(std::span<const std::uint8_t> zip, std::size_t at)
		{
			std::uint16_t value;
			std::memcpy(&value, zip.data() + at, sizeof(value));
			return value;
		}

		std::uint32_t U32(std::span<const std::uint8_t> zip, std::size_t at)
		{
			std::uint32_t value;
			std::memcpy(&value, zip.data() + at, sizeof(value));
			return value;
		}

		bool Fits(std::span<const std::uint8_t> zip, std::size_t at, std::size_t size)
		{
			return at <= zip.size() && size <= zip.size() - at;
		}

		std::optional<std::size_t> FindEnd(std::span<const std::uint8_t> zip)
		{
			if (zip.size() < EndSize)
				return std::nullopt;
			std::size_t last = zip.size() - EndSize;
			std::size_t first = last > MaxComment ? last - MaxComment : 0;
			for (std::size_t at = last + 1; at-- > first;)
			{
				if (U32(zip, at) == EndSignature)
					return at;
			}
			return std::nullopt;
		}

		/// Empty for a name that leaves the folder
		std::string SafeName(std::string_view raw)
		{
			std::string name(raw);
			std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			std::ranges::replace(name, '\\', '/');
			if (name.empty() || name.front() == '/' || name.find(':') != std::string::npos)
				return {};
			std::string_view rest = name;
			while (!rest.empty())
			{
				auto slash = rest.find('/');
				auto part = rest.substr(0, slash);
				if (part.empty() || part == "." || part == "..")
					return {};
				rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
			}
			return name;
		}

		std::uint64_t Hash(std::span<const std::uint8_t> data)
		{
			std::uint64_t hash = 14695981039346656037ull;
			for (auto b : data)
				hash = (hash ^ b) * 1099511628211ull;
			return hash;
		}

		/// <map>_<16 hex digits>
		bool IsFolderOf(std::string_view folder, std::string_view map)
		{
			if (folder.size() != map.size() + 17 || !folder.starts_with(map) || folder[map.size()] != '_')
				return false;
			return std::ranges::all_of(folder.substr(map.size() + 1), [](unsigned char c) { return std::isxdigit(c) != 0; });
		}
	}

	std::expected<Pakfile, std::string> ReadPakfile(std::span<const std::uint8_t> zip)
	{
		Pakfile pak;
		if (zip.empty())
			return pak;
		auto end = FindEnd(zip);
		if (!end)
			return std::unexpected("no end of central directory");
		std::size_t count = U16(zip, *end + 10);
		std::size_t at = U32(zip, *end + 16);

		for (std::size_t i = 0; i < count; ++i)
		{
			if (!Fits(zip, at, CentralSize) || U32(zip, at) != CentralSignature)
				return std::unexpected(std::format("entry {} of {}: bad central directory header", i, count));
			auto method = U16(zip, at + 10);
			std::size_t packedSize = U32(zip, at + 20);
			std::size_t size = U32(zip, at + 24);
			std::size_t nameLength = U16(zip, at + 28);
			std::size_t extraLength = U16(zip, at + 30);
			std::size_t commentLength = U16(zip, at + 32);
			std::size_t local = U32(zip, at + 42);
			if (!Fits(zip, at + CentralSize, nameLength))
				return std::unexpected(std::format("entry {} of {}: name past the end", i, count));
			std::string_view raw(reinterpret_cast<const char*>(zip.data() + at + CentralSize), nameLength);
			at += CentralSize + nameLength + extraLength + commentLength;

			// folders
			if (raw.empty() || raw.back() == '/' || raw.back() == '\\')
				continue;
			auto name = SafeName(raw);
			if (name.empty())
			{
				++pak.unsafe;
				continue;
			}

			if (!Fits(zip, local, LocalSize) || U32(zip, local) != LocalSignature)
				return std::unexpected(std::format("{}: bad local header", name));
			std::size_t data = local + LocalSize + U16(zip, local + 26) + U16(zip, local + 28);
			if (!Fits(zip, data, packedSize))
				return std::unexpected(std::format("{}: data past the end", name));
			auto packed = zip.subspan(data, packedSize);

			PakfileEntry entry{std::move(name), {}};
			if (method == Stored)
			{
				if (packedSize != size)
					return std::unexpected(std::format("{}: stored, but {} bytes packed for {}", entry.name, packedSize, size));
				entry.data.assign(packed.begin(), packed.end());
			}
			else if (method == Lzma)
			{
				if (packedSize < LzmaHeaderSize + LzmaPropertiesSize || U16(zip, data + 2) != LzmaPropertiesSize)
					return std::unexpected(std::format("{}: bad LZMA header", entry.name));
				entry.data.resize(size);
				const auto* stream = packed.data() + LzmaHeaderSize + LzmaPropertiesSize;
				if (!LZMA_UncompressRaw(packed.data() + LzmaHeaderSize, stream, packedSize - LzmaHeaderSize - LzmaPropertiesSize,
						entry.data.data(), size))
					return std::unexpected(std::format("{}: LZMA data doesn't decompress", entry.name));
			}
			else
				return std::unexpected(std::format("{}: compression method {}", entry.name, method));
			pak.entries.push_back(std::move(entry));
		}
		return pak;
	}

	std::expected<std::filesystem::path, std::string> UnpackPakfile(std::string_view map, std::span<const std::uint8_t> zip,
		const std::filesystem::path& cache)
	{
		std::error_code error;
		auto name = std::format("{}_{:016x}", map, Hash(zip));
		auto folder = cache / name;
		if (!std::filesystem::is_directory(folder, error))
		{
			auto pak = ReadPakfile(zip);
			if (!pak)
				return std::unexpected(pak.error());
			auto partial = folder;
			partial += ".part";
			std::filesystem::remove_all(partial, error);
			std::filesystem::create_directories(partial, error);
			if (error)
				return std::unexpected(std::format("can't make {}: {}", partial.string(), error.message()));
			for (const auto& entry : pak->entries)
			{
				auto path = partial / entry.name;
				std::filesystem::create_directories(path.parent_path(), error);
				std::ofstream out(path, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(entry.data.data()), static_cast<std::streamsize>(entry.data.size()));
				if (!out)
					return std::unexpected(std::format("can't write {}", path.string()));
			}
			std::filesystem::rename(partial, folder, error);
			if (error)
				return std::unexpected(std::format("can't write {}: {}", folder.string(), error.message()));
		}

		std::vector<std::filesystem::path> stale;
		for (const auto& other : std::filesystem::directory_iterator(cache, error))
		{
			auto otherName = other.path().filename().string();
			if (otherName != name && IsFolderOf(otherName, map))
				stale.push_back(other.path());
		}
		for (const auto& path : stale)
			std::filesystem::remove_all(path, error);
		return folder;
	}
}
