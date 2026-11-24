#pragma once

#include "gmx/patching/patch.h"

#include <memory>
#include <string>
#include <vector>

namespace gmx
{
	struct PatchFailure
	{
		std::string patch;
		std::string reason;
	};

	struct PatchReport
	{
		std::vector<std::string> applied;
		std::vector<PatchFailure> failures;
	};

	class PatchRegistry
	{
	public:
		void Add(std::unique_ptr<Patch> patch);

		/// Applies every patch for this module, and keeps going past failures so they all get reported
		PatchReport ApplyFor(const ModuleImage& image);

	private:
		std::vector<std::unique_ptr<Patch>> patches_;
	};
}
