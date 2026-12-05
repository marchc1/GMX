#include "gmxmaplib.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

// Valve's LZMA glue, as the stock lumps use it
bool LZMA_Uncompress(unsigned char* pInBuffer, unsigned char** ppOutBuffer, unsigned int* pOutSize);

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

	bool Load(const std::uint8_t* data, std::size_t size, Map& map, std::string* error)
	{
		StockHeader header;
		if (!StockHeaderOf(data, size, header))
			return Fail(error, "not a BSP of version 19 to 21");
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
		Directory directory;
		if (found->length < static_cast<std::int32_t>(sizeof(Directory)) || !ReadAt(data, size, static_cast<std::size_t>(found->offset), directory))
			return Fail(error, "the GMX directory is cut short");
		if (directory.magic != DirectoryMagic)
			return Fail(error, "the GMX directory's magic is wrong");
		if (directory.version != DirectoryVersion || directory.lumpCount != LumpCount)
			return Fail(error, "GMX directory version %u with %u lumps, this reads version %u with %d", directory.version,
				directory.lumpCount, DirectoryVersion, LumpCount);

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
			if (entry.length == 0)
				continue;
			if (entry.offset > size || size - entry.offset < entry.length)
				return Fail(error, "GMX lump %d is cut short", i);
			const auto* raw = data + entry.offset;
			if (!(entry.flags & LumpCompressed))
			{
				lump.data.assign(raw, raw + entry.length);
				continue;
			}
			Bytes in(raw, raw + entry.length);
			unsigned char* out = nullptr;
			unsigned int outSize = 0;
			if (!LZMA_Uncompress(in.data(), &out, &outSize))
				return Fail(error, "GMX lump %d's LZMA data doesn't decompress", i);
			lump.data.assign(out, out + outSize);
			free(out);
			if (lump.data.size() != entry.fullLength)
				return Fail(error, "GMX lump %d is %zu bytes decompressed, its entry says %llu", i, lump.data.size(),
					static_cast<unsigned long long>(entry.fullLength));
		}
		return true;
	}

	bool Attach(const Bytes& stock, const std::array<Lump, LumpCount>& lumps, Bytes& out, std::string* error)
	{
		StockHeader header;
		if (!StockHeaderOf(stock.data(), stock.size(), header))
			return Fail(error, "the stub isn't a BSP of version 19 to 21");
		std::vector<GameLumpEntry> entries;
		if (!GameLumpEntries(stock.data(), stock.size(), header, entries))
			return Fail(error, "the stub's game lump is cut short");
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
			entry.length = lumps[i].data.size();
			entry.fullLength = lumps[i].data.size();
			out.insert(out.end(), lumps[i].data.begin(), lumps[i].data.end());
		}
		std::memcpy(out.data() + directoryAt, &directory, sizeof(Directory));
		copyLump(StockPakfileLump);
		if (out.size() > 0x7FFFFFFFu)
			return Fail(error, "the map is %zu bytes, past the 2 GB the engine's lump offsets reach", out.size());
		std::memcpy(out.data(), &written, sizeof(StockHeader));
		return true;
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
