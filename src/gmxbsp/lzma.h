#pragma once

#include <cstddef>

/// A raw LZMA stream with its 5 property bytes kept apart, as zip entries hold it. False unless it fills output exactly
bool LZMA_UncompressRaw(const unsigned char* properties, const unsigned char* input, std::size_t inputSize, unsigned char* output,
	std::size_t outputSize);
