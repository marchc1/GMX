#pragma once

#include "gmx/patching/patch.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gmx
{
	struct PatchFailure
	{
		std::string patch;
		std::string reason;
		bool followsSwitch = true;
	};

	struct PatchReport
	{
		std::vector<std::string> applied;
		std::vector<PatchFailure> failures;
	};

	class PatchRegistry
	{
	public:
		/// followsSwitch: the detours the patch enables follow GMX's switch, once detours do (hooking/detour.h)
		void Add(std::unique_ptr<Patch> patch, bool followsSwitch = true);
		/// Drops a patch by name before anything is applied
		void Remove(std::string_view name);

		/// Applies every patch for this module, and keeps going past failures so they all get reported
		PatchReport ApplyFor(const ModuleImage& image);

	private:
		struct Entry
		{
			std::unique_ptr<Patch> patch;
			bool followsSwitch = true;
		};

		std::vector<Entry> patches_;
	};
}
