#include "gmx/server/collider_chunks.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/vphysics/vphysics_patch.h"
#include "gmx/world/world.h"

namespace gmx::server
{
	void UpdateColliderChunks()
	{
		const auto& interfaces = vphysics::PhysicsInterfaces();
		auto* doubles = vphysics::DoublePhysicsObjects();
		if (!doubles || !interfaces.physics || !world::CurrentWorld())
			return;
		auto* environment = vphysics::Virtual<vphysics::GetEnvironmentFn>(interfaces.physics, vphysics::GetActiveEnvironmentByIndexSlot)(
			interfaces.physics, 0);
		if (!environment)
			return;
		int count = 0;
		auto* const* objects = vphysics::Virtual<vphysics::GetObjectListFn>(environment, vphysics::GetObjectListSlot)(environment, &count);
		for (int i = 0; i < count; ++i)
		{
			if (vphysics::Virtual<vphysics::IsStaticFn>(objects[i], vphysics::IsStaticSlot)(objects[i]))
				continue;
			engine::SetCollider(objects[i], doubles->GetPosition(static_cast<vphysics::GamePhysicsObject*>(objects[i])).position);
		}
	}
}
