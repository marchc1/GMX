#include "gmx/vphysics/vphysics_patch.h"

#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		std::optional<PhysicsObjectDouble>& Objects()
		{
			static std::optional<PhysicsObjectDouble> objects;
			return objects;
		}
	}

	std::expected<void, std::string> DoubleInterfacePatch::Apply(const ModuleImage& image)
	{
		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		Objects().emplace(*binary);
		return {};
	}

	const PhysicsObjectDouble* DoublePhysicsObjects()
	{
		return Objects() ? &*Objects() : nullptr;
	}
}
