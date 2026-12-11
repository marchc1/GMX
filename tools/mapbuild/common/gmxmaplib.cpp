#include "gmxmaplib.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <execution>
#include <new>
#include <numeric>
#include <stdexcept>

#include <zstd.h>

// Valve's LZMA glue, as the stock lumps use it
bool LZMA_Uncompress(unsigned char* pInBuffer, unsigned char** ppOutBuffer, unsigned int* pOutSize);
unsigned char* LZMA_Compress(unsigned char* pInput, unsigned int inputSize, unsigned int* pOutputSize);

namespace gmxmap
{
	namespace
	{
		bool Fail(std::string* error, const char* format, ...)
		{
			if (error)
			{
				char text[512];
				va_list args;
				va_start(args, format);
				std::vsnprintf(text, sizeof(text), format, args);
				va_end(args);
				*error = text;
			}
			return false;
		}

		/// Valve's LZMA header: "LZMA", the size unpacked, the size packed, then 5 property bytes. Whether the packed data
		/// it gives a size for is all in length, and its size unpacked
		bool LzmaFits(const std::uint8_t* raw, std::size_t length, std::uint64_t& unpacked)
		{
			constexpr std::size_t HeaderSize = 17;
			if (length < HeaderSize || std::memcmp(raw, "LZMA", 4) != 0)
				return false;
			std::uint32_t full = 0, packed = 0;
			std::memcpy(&full, raw + 4, sizeof(full));
			std::memcpy(&packed, raw + 8, sizeof(packed));
			unpacked = full;
			return packed <= length - HeaderSize;
		}

		template <class T>
		bool ReadAt(const std::uint8_t* data, std::size_t size, std::size_t offset, T& out)
		{
			if (offset > size || size - offset < sizeof(T))
				return false;
			std::memcpy(&out, data + offset, sizeof(T));
			return true;
		}

		template <class T>
		void Append(Bytes& out, const T& value)
		{
			auto at = out.size();
			out.resize(at + sizeof(T));
			std::memcpy(out.data() + at, &value, sizeof(T));
		}

		void Align(Bytes& out, std::size_t alignment)
		{
			out.resize((out.size() + alignment - 1) / alignment * alignment);
		}

		bool StockHeaderOf(const std::uint8_t* data, std::size_t size, StockHeader& header)
		{
			if (!ReadAt(data, size, 0, header))
				return false;
			return header.ident == StockIdent && header.version >= 19 && header.version <= 21;
		}

		/// The game lump's entries. False when the file is too short for them
		bool GameLumpEntries(const std::uint8_t* data, std::size_t size, const StockHeader& header, std::vector<GameLumpEntry>& entries)
		{
			const auto& lump = header.lumps[StockGameLump];
			entries.clear();
			if (lump.length < 4)
				return true;
			std::int32_t count = 0;
			if (!ReadAt(data, size, static_cast<std::size_t>(lump.offset), count) || count < 0 ||
				static_cast<std::size_t>(count) > (static_cast<std::size_t>(lump.length) - 4) / sizeof(GameLumpEntry))
				return false;
			entries.resize(static_cast<std::size_t>(count));
			for (std::size_t i = 0; i < entries.size(); ++i)
			{
				if (!ReadAt(data, size, static_cast<std::size_t>(lump.offset) + 4 + i * sizeof(GameLumpEntry), entries[i]))
					return false;
			}
			return true;
		}
	}

	std::size_t DirectoryProbeSize(const std::uint8_t* header, std::size_t size)
	{
		StockHeader stock;
		if (!StockHeaderOf(header, size, stock))
			return 0;
		const auto& lump = stock.lumps[StockGameLump];
		if (lump.offset < 0 || lump.length < 4)
			return sizeof(StockHeader);
		// the count, and at most a few hundred entries
		return static_cast<std::size_t>(lump.offset) + std::min<std::size_t>(static_cast<std::size_t>(lump.length), 4 + 256 * sizeof(GameLumpEntry));
	}

	bool HasDirectory(const std::uint8_t* data, std::size_t size)
	{
		StockHeader header;
		std::vector<GameLumpEntry> entries;
		if (!StockHeaderOf(data, size, header) || !GameLumpEntries(data, size, header, entries))
			return false;
		return std::any_of(entries.begin(), entries.end(), [](const GameLumpEntry& entry) { return entry.id == DirectoryId; });
	}

	namespace
	{
		/// Zstandard's level for the chunks written
		constexpr int ZstdLevel = 19;

		/// A LumpChunked lump's chunks, decompressed in parallel. False unless they fill fullLength exactly
		bool LoadChunked(const std::uint8_t* raw, const DirectoryEntry& entry, Bytes& out)
		{
			ChunkedHeader header;
			if (entry.length < sizeof(header))
				return false;
			std::memcpy(&header, raw, sizeof(header));
			if (header.chunkLength == 0 || header.chunkCount != (entry.fullLength + header.chunkLength - 1) / header.chunkLength ||
				(entry.length - sizeof(header)) / sizeof(std::uint64_t) < header.chunkCount)
				return false;
			std::vector<std::uint64_t> starts(header.chunkCount + 1);
			starts[0] = sizeof(header) + header.chunkCount * sizeof(std::uint64_t);
			for (std::uint64_t k = 0; k < header.chunkCount; ++k)
			{
				std::uint64_t length;
				std::memcpy(&length, raw + sizeof(header) + k * sizeof(std::uint64_t), sizeof(length));
				starts[k + 1] = starts[k] + length;
				if (length > entry.length || starts[k + 1] > entry.length)
					return false;
			}
			out.resize(entry.fullLength);
			std::vector<std::uint64_t> order(header.chunkCount);
			std::iota(order.begin(), order.end(), std::uint64_t{0});
			std::atomic<bool> good = true;
			bool zstd = (entry.flags & LumpZstd) != 0;
			std::for_each(std::execution::par, order.begin(), order.end(), [&](std::uint64_t k) {
				auto first = k * header.chunkLength;
				auto expected = std::min(header.chunkLength, entry.fullLength - first);
				if (starts[k + 1] == starts[k])
				{
					good = false;
					return;
				}
				if (zstd)
				{
					auto made = ZSTD_decompress(out.data() + first, expected, raw + starts[k], starts[k + 1] - starts[k]);
					if (ZSTD_isError(made) || made != expected)
						good = false;
					return;
				}
				Bytes in(raw + starts[k], raw + starts[k + 1]);
				std::uint64_t unpacked = 0;
				if (!LzmaFits(in.data(), in.size(), unpacked) || unpacked != expected)
				{
					good = false;
					return;
				}
				unsigned char* chunk = nullptr;
				unsigned int chunkSize = 0;
				if (!LZMA_Uncompress(in.data(), &chunk, &chunkSize) || chunkSize != expected)
					good = false;
				else
					std::memcpy(out.data() + first, chunk, chunkSize);
				free(chunk);
			});
			return good;
		}

		/// data in LumpChunked's chunks, Zstandard frames compressed in parallel. False when a chunk doesn't compress
		bool WriteChunked(const Bytes& data, Bytes& out)
		{
			ChunkedHeader header{ChunkLength, (data.size() + ChunkLength - 1) / ChunkLength};
			std::vector<Bytes> chunks(header.chunkCount);
			std::vector<std::uint64_t> order(header.chunkCount);
			std::iota(order.begin(), order.end(), std::uint64_t{0});
			std::atomic<bool> good = true;
			std::for_each(std::execution::par, order.begin(), order.end(), [&](std::uint64_t k) {
				auto first = k * ChunkLength;
				auto length = static_cast<std::size_t>(std::min<std::uint64_t>(ChunkLength, data.size() - first));
				chunks[k].resize(ZSTD_compressBound(length));
				auto packed = ZSTD_compress(chunks[k].data(), chunks[k].size(), data.data() + first, length, ZstdLevel);
				if (ZSTD_isError(packed))
					good = false;
				else
					chunks[k].resize(packed);
			});
			if (!good)
				return false;
			Append(out, header);
			for (const auto& chunk : chunks)
				Append(out, static_cast<std::uint64_t>(chunk.size()));
			for (const auto& chunk : chunks)
				out.insert(out.end(), chunk.begin(), chunk.end());
			return true;
		}
	}

	namespace
	{
		bool DirectoryOf(const std::uint8_t* data, std::size_t size, const StockHeader& header, Directory& directory, std::string* error)
		{
			std::vector<GameLumpEntry> entries;
			if (!GameLumpEntries(data, size, header, entries))
				return Fail(error, "the game lump is cut short");
			const GameLumpEntry* found = nullptr;
			for (const auto& entry : entries)
			{
				if (entry.id == DirectoryId)
					found = &entry;
			}
			if (!found)
				return Fail(error, "no GMX directory in the game lump");
			if (found->length < static_cast<std::int32_t>(sizeof(Directory)) || !ReadAt(data, size, static_cast<std::size_t>(found->offset), directory))
				return Fail(error, "the GMX directory is cut short");
			if (directory.magic != DirectoryMagic)
				return Fail(error, "the GMX directory's magic is wrong");
			if (directory.version != DirectoryVersion || directory.lumpCount != LumpCount)
				return Fail(error, "GMX directory version %u with %u lumps, this reads version %u with %d", directory.version,
					directory.lumpCount, DirectoryVersion, LumpCount);
			return true;
		}

		/// Lump i's data from how it's stored, raw: entry.length bytes
		bool Decode(const std::uint8_t* raw, const DirectoryEntry& entry, int i, Bytes& out, std::string* error)
		{
			out.clear();
			if (!(entry.flags & LumpCompressed))
			{
				out.assign(raw, raw + entry.length);
				return true;
			}
			if (entry.flags & LumpChunked)
			{
				if (!LoadChunked(raw, entry, out))
					return Fail(error, "GMX lump %d's chunks don't decompress to its length", i);
				return true;
			}
			Bytes in(raw, raw + entry.length);
			std::uint64_t claimed = 0;
			if (!LzmaFits(in.data(), in.size(), claimed) || claimed != entry.fullLength)
				return Fail(error, "GMX lump %d's LZMA header doesn't fit its entry", i);
			unsigned char* unpacked = nullptr;
			unsigned int unpackedSize = 0;
			if (!LZMA_Uncompress(in.data(), &unpacked, &unpackedSize))
				return Fail(error, "GMX lump %d's LZMA data doesn't decompress", i);
			out.assign(unpacked, unpacked + unpackedSize);
			free(unpacked);
			if (out.size() != entry.fullLength)
				return Fail(error, "GMX lump %d is %zu bytes decompressed, its entry says %llu", i, out.size(),
					static_cast<unsigned long long>(entry.fullLength));
			return true;
		}
	}

	namespace
	{
		bool LoadUnguarded(const std::uint8_t* data, std::size_t size, Map& map, std::string* error, const std::array<bool, LumpCount>* skip)
		{
			StockHeader header;
			if (!StockHeaderOf(data, size, header))
				return Fail(error, "not a BSP of version 19 to 21");
			Directory directory;
			if (!DirectoryOf(data, size, header, directory, error))
				return false;

			const auto& entityLump = header.lumps[StockEntitiesLump];
			if (entityLump.offset < 0 || entityLump.length < 0 ||
				static_cast<std::size_t>(entityLump.offset) + static_cast<std::size_t>(entityLump.length) > size)
				return Fail(error, "the entity lump is cut short");
			map.entities.assign(reinterpret_cast<const char*>(data) + entityLump.offset, static_cast<std::size_t>(entityLump.length));
			while (!map.entities.empty() && map.entities.back() == '\0')
				map.entities.pop_back();

			for (int i = 0; i < LumpCount; ++i)
			{
				const auto& entry = directory.lumps[i];
				auto& lump = map.lumps[i];
				lump.version = entry.version;
				lump.data.clear();
				// written again as it came, packed or not
				lump.compress = (entry.flags & LumpCompressed) != 0;
				if (entry.length == 0 || (skip && (*skip)[i]))
					continue;
				if (entry.offset > size || size - entry.offset < entry.length)
					return Fail(error, "GMX lump %d is cut short", i);
				if (!Decode(data + entry.offset, entry, i, lump.data, error))
					return false;
			}
			return true;
		}
	}

	bool Load(const std::uint8_t* data, std::size_t size, Map& map, std::string* error, const std::array<bool, LumpCount>* skip)
	{
		// sizes come from the file: one past what can be had fails the load, not the program
		try
		{
			return LoadUnguarded(data, size, map, error, skip);
		}
		catch (const std::bad_alloc&)
		{
			return Fail(error, "its lumps are bigger than there's memory for");
		}
		catch (const std::length_error&)
		{
			return Fail(error, "its lumps are bigger than there's memory for");
		}
	}

	bool StoredLumpOf(const std::uint8_t* data, std::size_t size, int lump, StoredLump& out, std::string* error)
	{
		out = StoredLump{};
		out.lump = lump;
		StockHeader header;
		if (!StockHeaderOf(data, size, header))
			return Fail(error, "not a BSP of version 19 to 21");
		Directory directory;
		if (!DirectoryOf(data, size, header, directory, error))
			return false;
		if (lump < 0 || lump >= LumpCount)
			return Fail(error, "there's no GMX lump %d", lump);
		const auto& entry = directory.lumps[lump];
		if (entry.length == 0)
			return true;
		if (entry.offset > size || size - entry.offset < entry.length)
			return Fail(error, "GMX lump %d is cut short", lump);
		out.entry = entry;
		out.data.assign(data + entry.offset, data + entry.offset + entry.length);
		return true;
	}

	bool Unpack(const StoredLump& stored, Bytes& out, std::string* error)
	{
		if (stored.data.empty())
		{
			out.clear();
			return true;
		}
		return Decode(stored.data.data(), stored.entry, stored.lump, out, error);
	}

	namespace
	{
		/// replace: a directory the stub has is dropped instead of refused
		bool Write(const Bytes& stock, const std::array<Lump, LumpCount>& lumps, bool replace, Bytes& out, std::string* error)
		{
			StockHeader header;
			if (!StockHeaderOf(stock.data(), stock.size(), header))
				return Fail(error, "the stub isn't a BSP of version 19 to 21");
			std::vector<GameLumpEntry> entries;
			if (!GameLumpEntries(stock.data(), stock.size(), header, entries))
				return Fail(error, "the stub's game lump is cut short");
			if (replace)
				entries.erase(std::remove_if(entries.begin(), entries.end(), [](const GameLumpEntry& entry) { return entry.id == DirectoryId; }),
					entries.end());
			for (const auto& entry : entries)
			{
				if (entry.id == DirectoryId)
					return Fail(error, "the stub has a GMX directory already");
				if (entry.flags & 1)
					return Fail(error, "the stub's game lump is compressed");
				if (entry.offset < 0 || entry.length < 0 || static_cast<std::size_t>(entry.offset) + static_cast<std::size_t>(entry.length) > stock.size())
					return Fail(error, "a game lump entry of the stub is cut short");
			}
			for (int i = 0; i < StockLumpCount; ++i)
			{
				const auto& lump = header.lumps[i];
				if (lump.length > 0 && (lump.offset < 0 || static_cast<std::size_t>(lump.offset) + static_cast<std::size_t>(lump.length) > stock.size()))
					return Fail(error, "the stub's lump %d is cut short", i);
			}

			StockHeader written = header;
			out.clear();
			out.resize(sizeof(StockHeader));
			auto copyLump = [&](int i) {
				auto& lump = written.lumps[i];
				if (header.lumps[i].length <= 0)
				{
					lump.offset = 0;
					lump.length = 0;
					return;
				}
				Align(out, 4);
				lump.offset = static_cast<std::int32_t>(out.size());
				out.insert(out.end(), stock.begin() + header.lumps[i].offset, stock.begin() + header.lumps[i].offset + header.lumps[i].length);
			};
			for (int i = 0; i < StockLumpCount; ++i)
			{
				if (i != StockGameLump && i != StockPakfileLump)
					copyLump(i);
			}

			// the game lump: the stub's entries and the directory, their data after the list
			Align(out, 4);
			auto gameStart = out.size();
			auto count = static_cast<std::int32_t>(entries.size() + 1);
			Append(out, count);
			auto listAt = out.size();
			out.resize(listAt + static_cast<std::size_t>(count) * sizeof(GameLumpEntry));
			std::vector<GameLumpEntry> moved = entries;
			for (std::size_t i = 0; i < entries.size(); ++i)
			{
				Align(out, 4);
				moved[i].offset = static_cast<std::int32_t>(out.size());
				out.insert(out.end(), stock.begin() + entries[i].offset, stock.begin() + entries[i].offset + entries[i].length);
			}
			Align(out, 16);
			GameLumpEntry directoryEntry{DirectoryId, 0, DirectoryGameLumpVersion, static_cast<std::int32_t>(out.size()),
				static_cast<std::int32_t>(sizeof(Directory))};
			moved.push_back(directoryEntry);
			auto directoryAt = out.size();
			out.resize(directoryAt + sizeof(Directory));
			std::memcpy(out.data() + listAt, moved.data(), moved.size() * sizeof(GameLumpEntry));
			written.lumps[StockGameLump].offset = static_cast<std::int32_t>(gameStart);
			written.lumps[StockGameLump].length = static_cast<std::int32_t>(out.size() - gameStart);
			written.lumps[StockGameLump].version = header.lumps[StockGameLump].version;

			// the GMX lumps, then the pakfile last
			Directory directory{};
			directory.magic = DirectoryMagic;
			directory.version = DirectoryVersion;
			directory.lumpCount = LumpCount;
			for (int i = 0; i < LumpCount; ++i)
			{
				auto& entry = directory.lumps[i];
				entry.version = lumps[i].version;
				if (lumps[i].data.empty())
					continue;
				Align(out, 16);
				entry.offset = out.size();
				entry.fullLength = lumps[i].data.size();
				Bytes packed;
				if (lumps[i].compress && WriteChunked(lumps[i].data, packed) && packed.size() < lumps[i].data.size())
				{
					entry.length = packed.size();
					entry.flags |= LumpCompressed | LumpChunked | LumpZstd;
					out.insert(out.end(), packed.begin(), packed.end());
				}
				else
				{
					entry.length = lumps[i].data.size();
					out.insert(out.end(), lumps[i].data.begin(), lumps[i].data.end());
				}
			}
			std::memcpy(out.data() + directoryAt, &directory, sizeof(Directory));
			copyLump(StockPakfileLump);
			if (out.size() > 0x7FFFFFFFu)
				return Fail(error, "the map is %zu bytes, past the 2 GB the engine's lump offsets reach", out.size());
			std::memcpy(out.data(), &written, sizeof(StockHeader));
			return true;
		}
	}

	bool Attach(const Bytes& stock, const std::array<Lump, LumpCount>& lumps, Bytes& out, std::string* error)
	{
		return Write(stock, lumps, false, out, error);
	}

	bool Rewrite(const Bytes& map, const std::array<Lump, LumpCount>& lumps, Bytes& out, std::string* error)
	{
		if (!HasDirectory(map.data(), map.size()))
			return Fail(error, "the map has no GMX directory");
		return Write(map, lumps, true, out, error);
	}

	std::uint32_t StringTable::Add(const std::string& text)
	{
		auto found = indices_.find(text);
		if (found != indices_.end())
			return found->second;
		auto index = static_cast<std::uint32_t>(strings_.size());
		strings_.push_back(text);
		indices_.emplace(text, index);
		return index;
	}

	Bytes StringTable::Write() const
	{
		Bytes out;
		auto count = static_cast<std::uint32_t>(strings_.size());
		Append(out, count);
		auto offsetsAt = out.size();
		out.resize(offsetsAt + strings_.size() * 4);
		for (std::size_t i = 0; i < strings_.size(); ++i)
		{
			auto offset = static_cast<std::uint32_t>(out.size());
			std::memcpy(out.data() + offsetsAt + i * 4, &offset, 4);
			out.insert(out.end(), strings_[i].begin(), strings_[i].end());
			out.push_back(0);
		}
		return out;
	}

	bool ReadStrings(const Bytes& lump, std::vector<std::string>& strings, std::string* error)
	{
		strings.clear();
		if (lump.empty())
			return true;
		std::uint32_t count = 0;
		if (!ReadAt(lump.data(), lump.size(), 0, count) || count > (lump.size() - 4) / 4)
			return Fail(error, "STRINGS: its count is past its end");
		strings.reserve(count);
		for (std::uint32_t i = 0; i < count; ++i)
		{
			std::uint32_t offset = 0;
			ReadAt(lump.data(), lump.size(), 4 + static_cast<std::size_t>(i) * 4, offset);
			if (offset >= lump.size())
				return Fail(error, "STRINGS: string %u starts past the end", i);
			const auto* start = reinterpret_cast<const char*>(lump.data()) + offset;
			const auto* end = static_cast<const char*>(std::memchr(start, 0, lump.size() - offset));
			if (!end)
				return Fail(error, "STRINGS: string %u has no end", i);
			strings.emplace_back(start, end);
		}
		return true;
	}

	Bytes WriteHullData(const HullData& data)
	{
		Bytes out;
		auto vertexCount = static_cast<std::uint32_t>(data.vertices.size());
		Append(out, vertexCount);
		for (const auto& vertex : data.vertices)
			Append(out, vertex);
		auto planeCount = static_cast<std::uint32_t>(data.planes.size());
		Append(out, planeCount);
		for (const auto& plane : data.planes)
			Append(out, plane);
		return out;
	}

	bool ReadHullData(const Bytes& lump, HullData& data, std::string* error)
	{
		data.vertices.clear();
		data.planes.clear();
		if (lump.empty())
			return true;
		std::uint32_t vertexCount = 0;
		if (!ReadAt(lump.data(), lump.size(), 0, vertexCount) || vertexCount > (lump.size() - 4) / sizeof(HullVertex))
			return Fail(error, "HULL_DATA: its vertices are cut short");
		data.vertices.resize(vertexCount);
		if (vertexCount)
			std::memcpy(data.vertices.data(), lump.data() + 4, vertexCount * sizeof(HullVertex));
		std::size_t at = 4 + vertexCount * sizeof(HullVertex);
		std::uint32_t planeCount = 0;
		if (!ReadAt(lump.data(), lump.size(), at, planeCount) || planeCount > (lump.size() - at - 4) / sizeof(HullPlane))
			return Fail(error, "HULL_DATA: its planes are cut short");
		data.planes.resize(planeCount);
		if (planeCount)
			std::memcpy(data.planes.data(), lump.data() + at + 4, planeCount * sizeof(HullPlane));
		return true;
	}

	int Lightmap::StyleCount() const
	{
		int count = 0;
		while (count < 4 && styles[static_cast<std::size_t>(count)] != NoStyle)
			++count;
		return count;
	}

	Bytes WriteLightmaps(const Lightmaps& lightmaps)
	{
		Bytes out;
		LightmapsHeader header{static_cast<std::uint32_t>(lightmaps.columns.size()), static_cast<std::uint32_t>(lightmaps.meshes.size())};
		Append(out, header);
		auto entriesAt = out.size();
		std::size_t count = lightmaps.columns.size() + lightmaps.meshes.size();
		out.resize(entriesAt + count * sizeof(LightmapEntry));
		for (std::size_t i = 0; i < count; ++i)
		{
			const auto& lightmap = i < lightmaps.columns.size() ? lightmaps.columns[i] : lightmaps.meshes[i - lightmaps.columns.size()];
			LightmapEntry entry{};
			entry.dataOffset = NoOffset;
			std::memcpy(entry.styles, lightmap.styles.data(), 4);
			if (!lightmap.luxels.empty())
			{
				Align(out, 4);
				entry.dataOffset = out.size();
				entry.width = lightmap.width;
				entry.height = lightmap.height;
				entry.flags = lightmap.bumped ? LightmapBumped : 0u;
				auto at = out.size();
				out.resize(at + lightmap.luxels.size() * sizeof(ColorRGBExp32));
				std::memcpy(out.data() + at, lightmap.luxels.data(), lightmap.luxels.size() * sizeof(ColorRGBExp32));
			}
			else
				std::fill(std::begin(entry.styles), std::end(entry.styles), NoStyle);
			std::memcpy(out.data() + entriesAt + i * sizeof(LightmapEntry), &entry, sizeof(entry));
		}
		return out;
	}

	bool ReadLightmaps(const Bytes& lump, Lightmaps& lightmaps, std::string* error)
	{
		lightmaps.columns.clear();
		lightmaps.meshes.clear();
		if (lump.empty())
			return true;
		LightmapsHeader header{};
		if (!ReadAt(lump.data(), lump.size(), 0, header))
			return Fail(error, "LIGHTMAPS: its header is cut short");
		std::size_t count = static_cast<std::size_t>(header.columnCount) + header.meshCount;
		if (count > (lump.size() - sizeof(header)) / sizeof(LightmapEntry))
			return Fail(error, "LIGHTMAPS: its entries are cut short");
		for (std::size_t i = 0; i < count; ++i)
		{
			LightmapEntry entry{};
			ReadAt(lump.data(), lump.size(), sizeof(header) + i * sizeof(LightmapEntry), entry);
			Lightmap lightmap;
			if (entry.dataOffset != NoOffset)
			{
				lightmap.width = entry.width;
				lightmap.height = entry.height;
				std::memcpy(lightmap.styles.data(), entry.styles, 4);
				lightmap.bumped = (entry.flags & LightmapBumped) != 0;
				std::size_t luxels = static_cast<std::size_t>(lightmap.StyleCount()) * lightmap.MapCount() * lightmap.width * lightmap.height;
				if (entry.dataOffset > lump.size() || (lump.size() - entry.dataOffset) / sizeof(ColorRGBExp32) < luxels)
					return Fail(error, "LIGHTMAPS: lightmap %zu is cut short", i);
				lightmap.luxels.resize(luxels);
				if (luxels)
					std::memcpy(lightmap.luxels.data(), lump.data() + entry.dataOffset, luxels * sizeof(ColorRGBExp32));
			}
			(i < header.columnCount ? lightmaps.columns : lightmaps.meshes).push_back(std::move(lightmap));
		}
		return true;
	}

	Bytes WriteInstanceLight(const InstanceLight& light)
	{
		Bytes out;
		Append(out, static_cast<std::uint32_t>(light.size()));
		auto entriesAt = out.size();
		out.resize(entriesAt + light.size() * sizeof(InstanceLightEntry));
		for (std::size_t i = 0; i < light.size(); ++i)
		{
			InstanceLightEntry entry{NoOffset, 0, 0};
			if (!light[i].empty())
			{
				entry.dataOffset = out.size();
				entry.vertexCount = static_cast<std::uint32_t>(light[i].size());
				auto at = out.size();
				out.resize(at + light[i].size() * sizeof(ColorRGBExp32));
				std::memcpy(out.data() + at, light[i].data(), light[i].size() * sizeof(ColorRGBExp32));
			}
			std::memcpy(out.data() + entriesAt + i * sizeof(InstanceLightEntry), &entry, sizeof(entry));
		}
		return out;
	}

	bool ReadInstanceLight(const Bytes& lump, InstanceLight& light, std::string* error)
	{
		light.clear();
		if (lump.empty())
			return true;
		std::uint32_t count = 0;
		if (!ReadAt(lump.data(), lump.size(), 0, count) || count > (lump.size() - 4) / sizeof(InstanceLightEntry))
			return Fail(error, "INSTANCE_LIGHT: its entries are cut short");
		light.resize(count);
		for (std::uint32_t i = 0; i < count; ++i)
		{
			InstanceLightEntry entry{};
			ReadAt(lump.data(), lump.size(), 4 + static_cast<std::size_t>(i) * sizeof(InstanceLightEntry), entry);
			if (entry.dataOffset == NoOffset)
				continue;
			if (entry.dataOffset > lump.size() || (lump.size() - entry.dataOffset) / sizeof(ColorRGBExp32) < entry.vertexCount)
				return Fail(error, "INSTANCE_LIGHT: instance %u's colours are cut short", i);
			light[i].resize(entry.vertexCount);
			if (entry.vertexCount)
				std::memcpy(light[i].data(), lump.data() + entry.dataOffset, entry.vertexCount * sizeof(ColorRGBExp32));
		}
		return true;
	}

	Bytes WriteAmbient(const Ambient& ambient)
	{
		Bytes out;
		Append(out, static_cast<std::uint32_t>(ambient.cells.size()));
		auto cells = BytesOf(ambient.cells);
		out.insert(out.end(), cells.begin(), cells.end());
		auto samples = BytesOf(ambient.samples);
		out.insert(out.end(), samples.begin(), samples.end());
		return out;
	}

	bool ReadAmbient(const Bytes& lump, Ambient& ambient, std::string* error)
	{
		ambient.cells.clear();
		ambient.samples.clear();
		if (lump.empty())
			return true;
		std::uint32_t count = 0;
		if (!ReadAt(lump.data(), lump.size(), 0, count) || count > (lump.size() - 4) / sizeof(AmbientCell))
			return Fail(error, "AMBIENT: its cells are cut short");
		ambient.cells.resize(count);
		if (count)
			std::memcpy(ambient.cells.data(), lump.data() + 4, count * sizeof(AmbientCell));
		std::size_t at = 4 + count * sizeof(AmbientCell);
		if ((lump.size() - at) % sizeof(AmbientSample) != 0)
			return Fail(error, "AMBIENT: its samples are cut short");
		ambient.samples.resize((lump.size() - at) / sizeof(AmbientSample));
		if (!ambient.samples.empty())
			std::memcpy(ambient.samples.data(), lump.data() + at, ambient.samples.size() * sizeof(AmbientSample));
		for (const auto& cell : ambient.cells)
		{
			if (cell.sampleFirst > ambient.samples.size() || ambient.samples.size() - cell.sampleFirst < cell.sampleCount)
				return Fail(error, "AMBIENT: a cell's samples are past the end");
		}
		return true;
	}

	std::size_t ColumnDataSize(std::uint32_t samplesPerColumn)
	{
		std::size_t samples = static_cast<std::size_t>(samplesPerColumn) * samplesPerColumn;
		return samples * 2 + samples * 3 + (samples + 7) / 8;
	}

	void WriteColumnSamples(const ColumnSamples& samples, Bytes& lump)
	{
		auto at = lump.size();
		lump.resize(at + samples.heights.size() * 2);
		if (!samples.heights.empty())
			std::memcpy(lump.data() + at, samples.heights.data(), samples.heights.size() * 2);
		lump.insert(lump.end(), samples.blend.begin(), samples.blend.end());
		lump.insert(lump.end(), samples.holes.begin(), samples.holes.end());
	}

	bool ReadColumnSamples(const Bytes& lump, std::uint64_t offset, std::uint32_t samplesPerColumn, ColumnSamples& samples,
		std::string* error)
	{
		std::size_t count = static_cast<std::size_t>(samplesPerColumn) * samplesPerColumn;
		if (offset > lump.size() || lump.size() - offset < ColumnDataSize(samplesPerColumn))
			return Fail(error, "COLUMNS: a column's samples are cut short");
		const auto* at = lump.data() + offset;
		samples.heights.resize(count);
		std::memcpy(samples.heights.data(), at, count * 2);
		at += count * 2;
		samples.blend.assign(at, at + count * 3);
		at += count * 3;
		samples.holes.assign(at, at + (count + 7) / 8);
		return true;
	}
}
