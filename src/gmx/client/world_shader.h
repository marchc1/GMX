#pragma once

// GMX_World (stdshaders/gmx_world.cpp), GMX's shader for BSP-inserts' world materials. It registers itself when gmx.dll is
// built with it. Plain types only: the shaders' C++ includes this beside the SDK's headers

namespace gmx::client
{
	struct WorldKeyValues
	{
		/// The KeyValues IMaterialSystem::CreateMaterial takes for a GMX_World material, which takes it over
		void* (*make)() = nullptr;
		/// A key of it set to a string value
		void (*set)(void* keyValues, const char* key, const char* value) = nullptr;
	};

	void SetWorldKeyValues(const WorldKeyValues& keyValues);
	/// Empty without GMX_World
	const WorldKeyValues& WorldMaterialKeyValues();
}
