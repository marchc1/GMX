#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// The client works relative to its frame (engine/double_queries.h), and its renderables and view ask the BSP where
// they are with points in that frame. The BSP has them as world points instead.
// Outside the map's bounds there's no world, but stock puts everything out there in solid leaves, which are never
// drawn, so a far prop is in no visible leaf. Out there is one open leaf here: a real empty leaf of the map with sky
// over it, which far renderables go into and get their light and fog from.
// From inside a stock map it's stock. From outside, or anywhere on a GMX world, the open leaf is drawn too, and the 3D
// skybox is drawn as the 2D one. On a GMX world, past the island's sky walls is out there too.
// A frame away from the origin is far from the map: the map's surfaces and leaves aren't drawn there, only the sky

namespace gmx::engine
{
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
		/// CSpatialPartition::Init, for the map's bounds
		std::uintptr_t partitionInit = 0;
		/// CM_PointContents
		std::uintptr_t pointContents = 0;
		/// CWorldRenderList's "sky is in view"
		std::ptrdiff_t skyVisible = 0;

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
