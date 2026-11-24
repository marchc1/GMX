#pragma once

#include "gmx/platform/module.h"

#include <expected>
#include <string>
#include <string_view>

namespace gmx
{
	class Patch
	{
	public:
		virtual ~Patch() = default;

		virtual std::string_view Name() const = 0;

		/// Lowercase module file name this patch applies to
		virtual std::string_view Module() const = 0;

		/// Called once, right after the module is mapped and before it initializes
		virtual std::expected<void, std::string> Apply(const ModuleImage& image) = 0;
	};
}
