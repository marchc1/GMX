#pragma once

#include "gmx/patching/patch.h"
#include "gmx/vphysics/physics_object_double.h"

namespace gmx::vphysics
{
	/// Finds what the double interface needs in vphysics.dll. Changes no code
	class DoubleInterfacePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics double interface"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};

	/// Null until vphysics.dll has loaded
	const PhysicsObjectDouble* DoublePhysicsObjects();
}
