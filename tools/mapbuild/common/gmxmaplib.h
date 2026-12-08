#pragma once

// GMX maps in memory (gmxmap.h): finding the GMX directory in a stock BSP, reading its lumps, and putting GMX lumps
// into a stock BSP that vbsp wrote, or into a GMX map in place of its own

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
		/// Written LZMA compressed in chunks (LumpChunked) where that's smaller and the program has the encoder (the game
		/// doesn't)
		bool compress = false;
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

	/// skip: lumps left empty, unread
	bool Load(const std::uint8_t* data, std::size_t size, Map& map, std::string* error, const std::array<bool, LumpCount>* skip = nullptr);

	/// A lump as the file stores it, packed or not
	struct StoredLump
	{
		int lump = 0;
		DirectoryEntry entry{};
		Bytes data;
	};

	/// One lump of a GMX map's file as it's stored, to be read later with Unpack. Empty data for a lump the map doesn't have
	bool StoredLumpOf(const std::uint8_t* data, std::size_t size, int lump, StoredLump& out, std::string* error);

	/// A stored lump's data, as Load reads it
	bool Unpack(const StoredLump& stored, Bytes& out, std::string* error);

	/// stock with the lumps added: its game lump gets the directory, the GMX lumps' data goes before the pakfile, which
	/// stays last. Empty lumps aren't written
	bool Attach(const Bytes& stock, const std::array<Lump, LumpCount>& lumps, Bytes& out, std::string* error);

	/// A GMX map with all its lumps replaced by lumps, as Attach writes them
	bool Rewrite(const Bytes& map, const std::array<Lump, LumpCount>& lumps, Bytes& out, std::string* error);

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

	/// One column's or mesh's light in LIGHTMAPS
	struct Lightmap
	{
		std::uint16_t width = 0;
		std::uint16_t height = 0;
		std::array<std::uint8_t, 4> styles{NoStyle, NoStyle, NoStyle, NoStyle};
		bool bumped = false;
		/// Per style, per map, width * height. Empty for no light
		std::vector<ColorRGBExp32> luxels;

		int StyleCount() const;
		int MapCount() const { return bumped ? 4 : 1; }
	};

	struct Lightmaps
	{
		std::vector<Lightmap> columns;
		std::vector<Lightmap> meshes;
	};

	Bytes WriteLightmaps(const Lightmaps& lightmaps);
	bool ReadLightmaps(const Bytes& lump, Lightmaps& lightmaps, std::string* error);

	/// INSTANCE_LIGHT: by instance, a colour per vertex, empty for none
	using InstanceLight = std::vector<std::vector<ColorRGBExp32>>;

	Bytes WriteInstanceLight(const InstanceLight& light);
	bool ReadInstanceLight(const Bytes& lump, InstanceLight& light, std::string* error);

	struct Ambient
	{
		std::vector<AmbientCell> cells;
		std::vector<AmbientSample> samples;
	};

	Bytes WriteAmbient(const Ambient& ambient);
	bool ReadAmbient(const Bytes& lump, Ambient& ambient, std::string* error);

	std::size_t ColumnDataSize(std::uint32_t samplesPerColumn);
	/// Appends one column's data to lump
	void WriteColumnSamples(const ColumnSamples& samples, Bytes& lump);
	bool ReadColumnSamples(const Bytes& lump, std::uint64_t offset, std::uint32_t samplesPerColumn, ColumnSamples& samples,
		std::string* error);
}
