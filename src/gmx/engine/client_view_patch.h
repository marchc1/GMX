#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <array>
#include <cstdint>
#include <optional>

// The client works relative to its frame (engine/double_queries.h), and its renderables and view ask the BSP where
// they are with points in that frame. The BSP has them as world points instead.
// Outside the map's bounds there's no world, but stock puts everything out there in solid leaves, which are never
// drawn, so a far prop is in no visible leaf. Out there is one open leaf here: a real empty leaf of the map with sky
// over it, which far renderables go into and get their light and fog from.
// From inside a stock map it's stock. From outside, or anywhere on a GMX world, the open leaf is drawn too, and the 3D
// skybox is drawn as the 2D one. A GMX world's own BSP is a stub, so on one everywhere is out there.
// What the view sees, the map's own lists and the water it sees are worked out with the view in the leaf it's really
// in: outside the map that's solid, as in stock, so all of the map is in view and there's no water.
// With the frame away from the origin, the map's surfaces are still in world space: its lists are built with the view
// and the frustum moved out by the frame, and drawn moved back by it

namespace gmx::engine
{
	/// After the map's world lists are drawn, in the same view and passes. flags are DrawWorldLists', the view's origin is
	/// in the frame's coordinates
	using WorldListsDrawnFn = void (*)(unsigned long flags, const math::Vector3d& view);
	void OnWorldListsDrawn(WorldListsDrawnFn drawn);

	struct FrustumPlane
	{
		math::Vector3f normal;
		float distance = 0.0f;
	};

	/// g_Frustum, the view's, in the frame's coordinates. A point is inside where normal . point >= distance for all six
	std::optional<std::array<FrustumPlane, 6>> ViewFrustum();

	struct ClientViewSites
	{
		/// CM_PointLeafnum
		std::uintptr_t pointLeaf = 0;
		/// CEngineBSPTree::EnumerateLeavesInBox, InSphere, AlongRay
		std::uintptr_t leavesInBox = 0;
		std::uintptr_t leavesInSphere = 0;
		std::uintptr_t leavesAlongRay = 0;
		/// CRender::BuildWorldLists, DrawWorldLists
		std::uintptr_t buildWorldLists = 0;
		std::uintptr_t drawWorldLists = 0;
		/// CEngineClient::IsSkyboxVisibleFromPoint
		std::uintptr_t skyboxVisible = 0;
		/// R_DrawSkyBox
		std::uintptr_t drawSkyBox = 0;
		/// The renderer's GetVisibleFogVolume
		std::uintptr_t fogVolume = 0;
		/// Map_VisSetup
		std::uintptr_t visSetup = 0;
		/// CSpatialPartition::Init, for the map's bounds
		std::uintptr_t partitionInit = 0;
		/// CM_PointContents
		std::uintptr_t pointContents = 0;
		/// CWorldRenderList's "sky is in view"
		std::ptrdiff_t skyVisible = 0;
		/// g_Frustum
		std::uintptr_t frustum = 0;

		static std::expected<ClientViewSites, std::string> Locate(const ModuleImage& image);
	};

	class ClientViewPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine client view"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
