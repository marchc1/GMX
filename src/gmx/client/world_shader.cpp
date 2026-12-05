#include "gmx/client/world_shader.h"

namespace gmx::client
{
	namespace
	{
		WorldKeyValues& Registered()
		{
			static WorldKeyValues keyValues;
			return keyValues;
		}
	}

	void SetWorldKeyValues(const WorldKeyValues& keyValues)
	{
		Registered() = keyValues;
	}

	const WorldKeyValues& WorldMaterialKeyValues()
	{
		return Registered();
	}
}
