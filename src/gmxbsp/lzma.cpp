// The LZMA calls gmxbsplib makes, on the LZMA SDK's decoder. Valve's lumps start with a 17-byte header: "LZMA",
// the uncompressed size, the compressed size, then the 5 property bytes

extern "C"
{
#include "LzmaDec.h"
}

#include <cstdlib>
#include <cstring>

namespace
{
	constexpr unsigned HeaderSize = 17;
	constexpr unsigned PropertiesOffset = 12;

	void* Allocate(void*, size_t size)
	{
		return std::malloc(size);
	}

	void Free(void*, void* address)
	{
		std::free(address);
	}

	ISzAlloc Allocator{Allocate, Free};
}

bool LZMA_Uncompress(unsigned char* input, unsigned char** output, unsigned int* outputSize)
{
	if (std::memcmp(input, "LZMA", 4) != 0)
		return false;
	unsigned int actualSize = 0;
	unsigned int lzmaSize = 0;
	std::memcpy(&actualSize, input + 4, sizeof(actualSize));
	std::memcpy(&lzmaSize, input + 8, sizeof(lzmaSize));

	auto* out = static_cast<unsigned char*>(std::malloc(actualSize ? actualSize : 1));
	if (!out)
		return false;
	SizeT outLength = actualSize;
	SizeT inLength = lzmaSize;
	ELzmaStatus status;
	SRes result = LzmaDecode(out, &outLength, input + HeaderSize, &inLength, input + PropertiesOffset, LZMA_PROPS_SIZE,
		LZMA_FINISH_END, &status, &Allocator);
	if (result != SZ_OK || outLength != actualSize)
	{
		std::free(out);
		return false;
	}
	*output = out;
	*outputSize = actualSize;
	return true;
}

bool LZMA_UncompressRaw(const unsigned char* properties, const unsigned char* input, std::size_t inputSize, unsigned char* output,
	std::size_t outputSize)
{
	SizeT outLength = outputSize;
	SizeT inLength = inputSize;
	ELzmaStatus status;
	SRes result = LzmaDecode(output, &outLength, input, &inLength, properties, LZMA_PROPS_SIZE, LZMA_FINISH_ANY, &status, &Allocator);
	return result == SZ_OK && outLength == outputSize;
}

/// Maps are only read here, never compressed
unsigned char* LZMA_Compress(unsigned char*, unsigned int, unsigned int*)
{
	return nullptr;
}
