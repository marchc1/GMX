#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

// Models' render-to-texture shadows fall the way the world's sun shines, set as r_shadowdir sets them. r_shadowdir is a
// cheat: its callback is called directly, CClientShadowMgr::SetShadowDirection behind it

namespace gmx::client
{
	/// The way shadows fall. Main thread. False when the patch didn't find r_shadowdir
	bool SetShadowDirection(const math::Vector3d& direction);

	class ShadowDirectionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client shadow direction"; }
		std::string_view Module() const override { return "client.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
