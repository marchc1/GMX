#include "gmx/patching/patch_registry.h"

namespace gmx
{
	void PatchRegistry::Add(std::unique_ptr<Patch> patch)
	{
		patches_.push_back(std::move(patch));
	}

	void PatchRegistry::Remove(std::string_view name)
	{
		std::erase_if(patches_, [&](const std::unique_ptr<Patch>& patch) { return patch->Name() == name; });
	}

	PatchReport PatchRegistry::ApplyFor(const ModuleImage& image)
	{
		PatchReport report;

		for (auto& patch : patches_)
		{
			if (patch->Module() != image.name)
				continue;

			if (auto applied = patch->Apply(image); applied)
				report.applied.emplace_back(patch->Name());
			else
				report.failures.push_back({std::string(patch->Name()), applied.error()});
		}

		return report;
	}
}
