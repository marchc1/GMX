#include "gmx/patching/patch_registry.h"

#include "gmx/hooking/detour.h"

namespace gmx
{
	void PatchRegistry::Add(std::unique_ptr<Patch> patch, bool followsSwitch)
	{
		patches_.push_back({std::move(patch), followsSwitch});
	}

	void PatchRegistry::Remove(std::string_view name)
	{
		std::erase_if(patches_, [&](const Entry& entry) { return entry.patch->Name() == name; });
	}

	PatchReport PatchRegistry::ApplyFor(const ModuleImage& image)
	{
		PatchReport report;

		for (auto& [patch, followsSwitch] : patches_)
		{
			if (patch->Module() != image.name)
				continue;

			Detour::SwitchRole role(followsSwitch);
			if (auto applied = patch->Apply(image); applied)
				report.applied.emplace_back(patch->Name());
			else
				report.failures.push_back({std::string(patch->Name()), applied.error(), followsSwitch});
		}

		return report;
	}
}
