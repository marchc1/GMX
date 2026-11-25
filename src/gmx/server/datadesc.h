#pragma once

#include "gmx/platform/module.h"

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

// Entity field offsets by name, from the game's own save/restore tables (DEFINE_FIELD and friends).
// Read before the module initializes, so tables filled in by static initializers are read from that code

namespace gmx::server
{
	/// typedescription_t::fieldType values used here
	enum class FieldType : int
	{
		/// Some entries store their type from a register, so it can't be read
		Unchecked = -1,
		String = 2,
		Vector = 3,
		Integer = 5,
		Character = 8,
		Custom = 11,
		PositionVector = 15,
	};

	std::expected<std::ptrdiff_t, std::string> FindDataDescOffset(const ModuleImage& image, std::string_view fieldName,
		FieldType type);
}
