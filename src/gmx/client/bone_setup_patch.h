#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>
#include <optional>

// Far from the frame an entity's bones are floats around a far point, as coarse as its position there. So for an
// entity that far, C_BaseAnimating::SetupBones runs with it placed at the frame: the bones come out exact around its
// origin, GMX keeps their world translations in double, and the floats go back where the engine would have put them,
// the attachments' as well. Not for parented entities, ones with children (a child at an attachment works its position
// out while the entity is placed), or ones with IK (it traces the world around where the entity is).
// Lua's bone functions on the client take the doubles (client/client_lua_patch.h)

namespace gmx::client
{
	/// Bones are being set up on this thread for an entity placed at the frame
	bool Placing();

	/// The origin an entity's floats are measured from while it's placed for its bones
	std::optional<math::Vector3d> PlacedOrigin(std::uint32_t handle);

	/// A cached bone's world translation in double, while the cache still has the floats GMX left there
	std::optional<math::Vector3d> ExactBone(std::uint32_t handle, int bone, const math::Vector3f& translation);

	class BoneSetupPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client bone setup"; }
		std::string_view Module() const override { return "client.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
