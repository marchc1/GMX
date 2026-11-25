#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

// Tells vphysics which constraint entity is being activated (gmx::vphysics::ConstraintSource): its double frame
// and the vector keyvalues Lua set on it. The constraint entities' CreateConstraint, and phys_spring's Activate

namespace gmx::server
{
	struct ConstraintSourceSites
	{
		struct Entry
		{
			const char* className;
			std::uintptr_t function;
		};
		/// CPhysConstraint::CreateConstraint per class, then CPhysicsSpring::Activate
		std::vector<Entry> entries;

		static std::expected<ConstraintSourceSites, std::string> Locate(const ModuleImage& image);
	};

	class ConstraintSourcesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server constraint sources"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
