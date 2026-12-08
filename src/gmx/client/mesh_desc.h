#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// MeshDesc_t as IMesh::LockMesh fills it in 2026.09.17: per attribute a stride, then pointers, then IndexDesc_t

namespace gmx::client::mesh_desc
{
	constexpr std::ptrdiff_t PositionSize = 0x00;
	constexpr std::ptrdiff_t NormalSize = 0x0c;
	constexpr std::ptrdiff_t ColorSize = 0x10;
	constexpr std::ptrdiff_t SpecularSize = 0x14;
	constexpr std::ptrdiff_t TexCoordSize = 0x18;
	constexpr std::ptrdiff_t TangentSSize = 0x38;
	constexpr std::ptrdiff_t TangentTSize = 0x3c;
	constexpr std::ptrdiff_t Position = 0x58;
	constexpr std::ptrdiff_t Normal = 0x70;
	constexpr std::ptrdiff_t Color = 0x78;
	constexpr std::ptrdiff_t Specular = 0x80;
	constexpr std::ptrdiff_t TexCoord = 0x88;
	constexpr std::ptrdiff_t TangentS = 0xc8;
	constexpr std::ptrdiff_t TangentT = 0xd0;
	constexpr std::ptrdiff_t FirstVertex = 0xe8;
	constexpr std::ptrdiff_t Indices = 0xf0;
	constexpr std::ptrdiff_t IndexSize = 0x100;
	constexpr std::size_t Size = 0x108;

	// IMesh
	constexpr int DrawSlot = 13;
	constexpr int LockMeshSlot = 18;
	constexpr int UnlockMeshSlot = 21;

	template <class T>
	T Get(const std::byte* desc, std::ptrdiff_t offset)
	{
		T value;
		std::memcpy(&value, desc + offset, sizeof(T));
		return value;
	}

	/// Where an attribute of a vertex goes, null for one the mesh doesn't have: its stride is 0 and it points at scratch
	inline std::byte* Attribute(const std::byte* desc, std::ptrdiff_t sizeAt, std::ptrdiff_t pointerAt, int vertex)
	{
		auto stride = Get<int>(desc, sizeAt);
		auto* pointer = Get<std::byte*>(desc, pointerAt);
		return stride > 0 && pointer ? pointer + static_cast<std::ptrdiff_t>(vertex) * stride : nullptr;
	}

	inline std::byte* TexCoordAt(const std::byte* desc, int set, int vertex)
	{
		return Attribute(desc, TexCoordSize + set * 4, TexCoord + set * 8, vertex);
	}

	/// Writes the indices, each after the mesh's first vertex
	inline void WriteIndices(const std::byte* desc, const std::uint16_t* indices, int count)
	{
		auto first = Get<int>(desc, FirstVertex);
		auto* out = Get<std::uint16_t*>(desc, Indices);
		auto stride = static_cast<int>(Get<std::uint8_t>(desc, IndexSize));
		for (int i = 0; out && stride > 0 && i < count; ++i)
			out[i * stride] = static_cast<std::uint16_t>(indices[i] + first);
	}
}
