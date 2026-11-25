#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// CCollisionProperty works an entity's surrounding bounds out in world space as float, then keeps them relative to
// its origin: far out both are quantized, 1024 units at 2^33, and so is everything the partition finds.
// Far out they're worked out with the entity at the origin, which leaves the relative bounds exact, and the
// partition is given them around the double origin. Traces against a far entity are clipped with it at the origin too,
// and an animating entity's bones are posed there for its hitboxes, then posed again where it is

namespace gmx::server
{
	struct CollisionPropertySites
	{
		/// What CCollisionProperty and CBaseEntity's networked m_Collision start with
		std::uintptr_t vtable = 0;
		std::uintptr_t networkedVTable = 0;
		/// CCollisionProperty::WorldSpaceSurroundingBounds
		std::uintptr_t worldSpaceSurroundingBounds = 0;
		/// CBaseAnimating::TestHitboxes, and Studio_GetBoneCache behind its GetBoneCache
		std::uintptr_t animatingTestHitboxes = 0;
		std::uintptr_t studioGetBoneCache = 0;

		static std::expected<CollisionPropertySites, std::string> Locate(const ModuleImage& image);
	};

	/// For an animating entity: its bones, posed again the next time they're asked for. False if it has none GMX knows
	bool PoseBonesAgain(std::byte* entity);

	class CollisionPropertyPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server collision property"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
