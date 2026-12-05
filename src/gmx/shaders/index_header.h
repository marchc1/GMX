#pragma once

#include "gmx/shaders/combo_spec.h"

#include <string>
#include <string_view>

// The .inc a Source shader's C++ includes to pick combos: <name>_Static_Index and <name>_Dynamic_Index with a Set<VAR>
// per combo variable, laid out like the ones Valve's fxc_prep.pl writes. Static indexes are the static combo times the
// dynamic combo count, which is what the shader API is handed

namespace gmx::shaders
{
	/// spec null writes the header for a shader with no .fxc: it only includes cshader.h
	std::string IndexHeader(std::string_view shaderName, const ComboSpec* spec);
}
