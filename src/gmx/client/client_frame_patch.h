#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <optional>

// On a GMX server the client keeps what it has relative to its frame, a double origin near its player
// (engine/double_queries.h): entity origins, their histories, prediction and rendering all stay small floats.
// Near the map the frame is the origin and the client is stock. Past it the frame follows the local player in steps,
// and each step shifts what the client holds by the step, at the start of a frame.
// Off GMX servers there's no frame at all

namespace gmx::client
{
	/// The frame's grid, and how far the player gets from it before it moves
	inline constexpr double FrameStep = 4096.0;
	inline constexpr double FrameReach = 8192.0;
	/// How far past the map's bounds the frame stays at the origin
	inline constexpr double MapMargin = 8192.0;

	/// Where the frame should be for a player at position, given where it is now
	math::Vector3d FrameFor(const math::Vector3d& position, const math::Vector3d& current,
		const std::optional<std::pair<math::Vector3d, math::Vector3d>>& map);

	/// Told after the frame moved by delta, everything else already shifted
	using FrameMoved = void (*)(const math::Vector3d& delta);
	void AddFrameListener(FrameMoved listener);

	class ClientFramePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client frame"; }
		std::string_view Module() const override { return "client.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
