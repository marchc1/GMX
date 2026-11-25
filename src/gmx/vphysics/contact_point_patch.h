#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>
#include <optional>

// A collision's contact point is a double in IVP. The game gets it as a float (PhysicsCollide's data.HitPos), 1024-unit
// steps at 2^33. Far ones are kept in double for a little while beside the float that went out

namespace gmx::vphysics
{
	struct ContactPointSites
	{
		/// CPhysicsCollisionData::GetContactPoint
		std::uintptr_t getContactPoint = 0;

		static std::expected<ContactPointSites, std::string> Locate(const ModuleImage& image);
	};

	/// The double behind a contact point the game was just given as these floats
	std::optional<math::Vector3d> RecentContactPoint(const math::Vector3f& floats);
	/// Whether one was given out lately. Costs nothing to ask
	bool HasRecentContactPoints();
	/// One less Lua call to look for it in
	void AgeRecentContactPoints();

	class ContactPointPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics far contact points"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
