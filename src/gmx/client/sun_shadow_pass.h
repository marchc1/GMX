#pragma once

#include "gmx/client/sun_cascades.h"
#include "gmx/math/vector.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>

// The sun's depth atlas: made once through the material system, its cascades drawn from the sun when they move or what
// they hold changes, one a frame once all are drawn, and the frame's constants queued for the render thread
// (client/sun_shadows.h)

namespace gmx::client
{
	class SunShadowPass
	{
	public:
		/// Draws what touches a cascade with the bound material, the model matrix free to push
		using CastersFn = std::function<void(void* context, const SunBasis& basis, const SunCascade& cascade)>;
		/// Changes when what touches a cascade does
		using SignatureFn = std::function<std::uint64_t(const SunBasis& basis, const SunCascade& cascade)>;

		/// Makes the atlas the first time. Main thread, outside a view. False when there's none
		bool Prepare(void* materials);

		/// Draws the cascades due and queues the frame's constants. sun is in vrad's units, nullopt for none. Main thread, in
		/// the main view before the world is drawn
		void Update(void* context, const std::optional<math::Vector3d>& sunDirection, const math::Vector3d& sun, const math::Vector3d& eye,
			const math::Vector3d& frame, const SignatureFn& signature, const CastersFn& casters);

		/// Every cascade drawn again, as for a new world
		void Forget();

		/// Draws how lit each point is instead of the world
		bool debug = false;
		/// Cascades drawn so far
		long long draws = 0;

	private:
		void Draw(void* context, int index, const SunCascade& cascade, const math::Vector3d& frame, const CastersFn& casters);

		void* atlas_ = nullptr;
		void* colour_ = nullptr;
		void* material_ = nullptr;
		bool tried_ = false;
		int resets_ = 0;
		std::optional<SunBasis> basis_;
		std::array<std::optional<SunCascade>, SunCascadeCount> drawn_;
		std::array<std::uint64_t, SunCascadeCount> signatures_{};
	};
}
