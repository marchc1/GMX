#pragma once

#include "gmx/client/sun_tiles.h"
#include "gmx/math/vector.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>

// The sun's depth atlas: made once through the material system, its tiles drawn from the sun as they come into a level's
// window, or again when what casts into them changes, and the frame's constants queued for the render thread
// (client/sun_shadows.h)

namespace gmx::client
{
	class SunShadowPass
	{
	public:
		/// Draws what casts into a square with the bound material, the model matrix free to push. clip and viewport (x, y,
		/// width, height) are the tile's, for what draws on the device itself
		using CastersFn = std::function<void(void* context, const SunBasis& basis, const SunSquare& square, const std::array<float, 16>& clip,
			const std::array<int, 4>& viewport)>;
		/// Changes when what casts into a square does
		using SignatureFn = std::function<std::uint64_t(const SunBasis& basis, const SunSquare& square)>;

		/// Makes the atlas the first time. Main thread, outside a view. False when there's none
		bool Prepare(void* materials);

		/// Draws the tiles due and queues the frame's constants. sun is in vrad's units, nullopt for none. Main thread, in
		/// the main view before the world is drawn
		void Update(void* context, const std::optional<math::Vector3d>& sunDirection, const math::Vector3d& sun, const math::Vector3d& eye,
			const math::Vector3d& frame, const SignatureFn& signature, const CastersFn& casters);

		/// Every tile drawn again, as for a new world
		void Forget();

		/// Draws how lit each point is instead of the world
		bool debug = false;
		/// Tiles drawn so far
		long long draws = 0;

	private:
		struct Slot
		{
			std::optional<SunTile> tile;
			std::uint64_t signature = 0;
		};

		void Draw(void* context, const SunTile& tile, const math::Vector3d& frame, const CastersFn& casters);
		Slot& SlotOf(const SunTile& tile);

		void* atlas_ = nullptr;
		void* colour_ = nullptr;
		void* material_ = nullptr;
		bool tried_ = false;
		int resets_ = 0;
		std::optional<SunBasis> basis_;
		std::array<std::optional<SunWindow>, SunLevels> windows_;
		/// What casts into each level's window, as last checked
		std::array<std::uint64_t, SunLevels> windowSignatures_{};
		std::array<std::array<Slot, SunWindowTiles * SunWindowTiles>, SunLevels> slots_;
	};
}
