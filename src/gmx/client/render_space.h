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

	/// The current render context's projection, row major for column vectors. Nullopt until the binary is set
	std::optional<std::array<float, 16>> CurrentProjection();

	/// Where the current view's eye is, from its view matrix
	std::optional<std::array<float, 3>> CurrentEye();

	/// MaterialFogMode_t
	enum class FogMode
	{
		None = 0,
		Linear = 1,
		/// Water's: how much of the way to a point is under fogZ
		LinearBelowFogZ = 2,
	};

	/// The fog the render context has for the view being drawn
	struct ViewFog
	{
		FogMode mode = FogMode::None;
		float start = 0.0f;
		float end = 0.0f;
		float fogZ = 0.0f;
		float maxDensity = 1.0f;
		std::array<unsigned char, 3> colour{};
	};

	/// Nullopt until the binary is set. Main thread
	std::optional<ViewFog> CurrentFog();

	/// The HDR tone mapping scale shaders multiply their colour by, 1 without HDR. Main thread
	float ToneMappingScale();
}
