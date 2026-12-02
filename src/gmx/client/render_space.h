#pragma once

#include "gmx/client/client_binary.h"

#include <array>
#include <optional>

// Where positions given to the material system are, from its current view and model matrices. In a 3D view with no
// model matrix they're world positions. A 2D view (HUDPaint, cam.Start2D) has the identity view and screen positions,
// and under a model matrix (cam.PushModelMatrix, cam.Start3D2D) they're that matrix's local positions

namespace gmx::client
{
	struct RenderSpace
	{
		bool view3D = true;
		bool modelIdentity = true;

		bool World() const { return view3D && modelIdentity; }
	};

	void SetRenderSpaceBinary(const ClientBinary& binary);

	/// What the current render context has. Until the binary is set, a 3D view with no model matrix
	RenderSpace CurrentRenderSpace();

	/// The current render context's projection times its view, as the material system keeps matrices: row major, for
	/// column vectors. Nullopt until the binary is set
	std::optional<std::array<float, 16>> CurrentViewProjection();
}
