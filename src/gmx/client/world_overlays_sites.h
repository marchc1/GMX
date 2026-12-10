#pragma once

#include "gmx/client/level_renderer_sites.h"
#include "gmx/patching/site.h"

// materialsystem.dll's interface slots for decals and shadows on a GMX map's surfaces (world_overlays.h). FindMaterial,
// Bind, the mapping size and the reference count are level_renderer_sites.h's

namespace gmx::client::sites
{
	// Slots in 2026.09.17

	// IMatRenderContext
	inline constexpr Value<int> GetDynamicMeshSlot = Value<int>("IMatRenderContext::GetDynamicMesh slot").With(Windows64, 54);
	// IMaterial
	/// A subrect material (decals/scorch1_subrect) is a part of its page's texture: whether it is one, and where the part
	/// is on it, 0 to 1. Its mapping size is the page's
	inline constexpr Value<int> InMaterialPageSlot = Value<int>("IMaterial::InMaterialPage slot").With(Windows64, 7);
	inline constexpr Value<int> MaterialOffsetSlot = Value<int>("IMaterial::GetMaterialOffset slot").With(Windows64, 8);
	inline constexpr Value<int> MaterialScaleSlot = Value<int>("IMaterial::GetMaterialScale slot").With(Windows64, 9);
	/// FindVar(name, found, complain), and the var's GetFloatValueInternal, as IMaterial:GetFloat calls them (+0x58 and
	/// +0xd8 from client.dll 0x18012c54d)
	inline constexpr Value<int> FindVarSlot = Value<int>("IMaterial::FindVar slot").With(Windows64, 11);
	inline constexpr Value<int> VarFloatSlot = Value<int>("IMaterialVar::GetFloatValueInternal slot").With(Windows64, 27);
}
