#pragma once

#include "gmx/shaders/combo_spec.h"

#include <cstdint>

// Shader sources built into gmx.dll as resources: the SDK's stdshaders, then GMX's own, which replace files of the same
// name

namespace gmx::shaders
{
	struct EmbeddedSource
	{
		const char* fileName;
		int resourceId;
	};

	/// The table the build generates for gmx.dll
	extern const EmbeddedSource EmbeddedSourceTable[];
	extern const int EmbeddedSourceCount;

	/// Reads the built in sources by file name, ignoring case
	SourceReader EmbeddedSources();

	/// Hash of every built in source's name and text
	std::uint64_t EmbeddedSourcesHash();
}
