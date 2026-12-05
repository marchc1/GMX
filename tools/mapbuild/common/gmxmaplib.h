#pragma once

// GMX maps in memory (gmxmap.h): finding the GMX directory in a stock BSP, reading its lumps, and putting GMX lumps
// into a stock BSP that vbsp wrote

#include "gmxmap.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace gmxmap
{
	using Bytes = std::vector<std::uint8_t>;

	struct Lump
	{
		Bytes data;
		std::uint32_t version = 1;
	};

	struct Map
	{
		/// The stock entity lump, its text without the closing zero
		std::string entities;
		std::array<Lump, LumpCount> lumps;
	};

	/// Whether the file is a stock BSP with a GMX directory. size can be just the start of the file, up to the end of
	/// the game lump's entry list: false when it's too short to tell
	bool HasDirectory(const std::uint8_t* data, std::size_t size);

	/// Where the game lump's entries end, for reading just enough of a file for HasDirectory. 0 when it isn't a BSP
	std::size_t DirectoryProbeSize(const std::uint8_t* header, std::size_t size);

	bool Load(const std::uint8_t* data, std::size_t size, Map& map, std::string* error);

	/// stock with the lumps added: its game lump gets the directory, the GMX lumps' data goes before the pakfile, which
	/// stays last. Empty lumps aren't written
	bool Attach(const Bytes& stock, const std::array<Lump, LumpCount>& lumps, Bytes& out, std::string* error);

	/// Records as a lump's bytes and back
	template <class T>
	Bytes BytesOf(const std::vector<T>& records)
	{
		Bytes bytes(records.size() * sizeof(T));
		if (!bytes.empty())
			std::memcpy(bytes.data(), records.data(), bytes.size());
		return bytes;
	}

	template <class T>
	std::vector<T> RecordsOf(const Bytes& bytes)
	{
		std::vector<T> records(bytes.size() / sizeof(T));
		if (!records.empty())
			std::memcpy(records.data(), bytes.data(), records.size() * sizeof(T));
		return records;
	}

	/// STRINGS, each string once
	class StringTable
	{
	public:
		std::uint32_t Add(const std::string& text);
		std::size_t Count() const { return strings_.size(); }
		Bytes Write() const;

	private:
		std::vector<std::string> strings_;
		std::unordered_map<std::string, std::uint32_t> indices_;
	};

	/// STRINGS read back. False when it's malformed
	bool ReadStrings(const Bytes& lump, std::vector<std::string>& strings, std::string* error);

	/// HULL_DATA as written
	struct HullData
	{
		std::vector<HullVertex> vertices;
		std::vector<HullPlane> planes;
	};

	Bytes WriteHullData(const HullData& data);
	bool ReadHullData(const Bytes& lump, HullData& data, std::string* error);

	/// A column's samples in its data
	struct ColumnSamples
	{
		std::vector<std::int16_t> heights;
		/// Three per sample
		std::vector<std::uint8_t> blend;
		std::vector<std::uint8_t> holes;
	};

	std::size_t ColumnDataSize(std::uint32_t samplesPerColumn);
	/// Appends one column's data to lump
	void WriteColumnSamples(const ColumnSamples& samples, Bytes& lump);
	bool ReadColumnSamples(const Bytes& lump, std::uint64_t offset, std::uint32_t samplesPerColumn, ColumnSamples& samples,
		std::string* error);
}
