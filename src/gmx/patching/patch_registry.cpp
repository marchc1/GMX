#include "gmx/patching/patch_registry.h"

namespace gmx
{
	void PatchRegistry::Add(std::unique_ptr<Patch> patch)
	{
		patches_.push_back(std::move(patch));
	}

	std::vector<PatchFailure> PatchRegistry::ApplyFor(const ModuleImage& image)
	{
		std::vector<PatchFailure> failures;

		for (auto& patch : patches_)
		{
			if (patch->Module() != image.name)
				continue;

			if (auto applied = patch->Apply(image); !applied)
				failures.push_back({std::string(patch->Name()), applied.error()});
		}

		return failures;
	}
}
