#include "gmx/vphysics/static_objects.h"

#include "gmx/vphysics/interface_sites.h"

#include "gmx/fatal.h"
#include "gmx/platform/module.h"
#include "gmx/platform/rtti.h"

namespace gmx::vphysics
{
	namespace
	{
		using CreateInterfaceFn = void* (*)(const char* name, int* code);
	}

	const InterfaceSlots& PhysicsSlots()
	{
		static const InterfaceSlots slots = [] {
			InterfaceSlots taken;
			auto take = [](const Value<int>& value, int& into) {
				auto got = value.Get();
				if (!got)
					Fatal(got.error());
				into = *got;
			};
			take(sites::GetActiveEnvironmentByIndexSlot, taken.getActiveEnvironmentByIndex);
			take(sites::CreatePolyObjectStaticSlot, taken.createPolyObjectStatic);
			take(sites::DestroyObjectSlot, taken.destroyObject);
			take(sites::CreateFluidControllerSlot, taken.createFluidController);
			take(sites::DestroyFluidControllerSlot, taken.destroyFluidController);
			take(sites::SimulateSlot, taken.simulate);
			take(sites::GetActiveObjectCountSlot, taken.getActiveObjectCount);
			take(sites::GetActiveObjectsSlot, taken.getActiveObjects);
			take(sites::GetObjectListSlot, taken.getObjectList);
			take(sites::DestroyCollideSlot, taken.destroyCollide);
			take(sites::BBoxToCollideSlot, taken.bBoxToCollide);
			take(sites::KeyParserCreateSlot, taken.keyParserCreate);
			take(sites::KeyParserDestroySlot, taken.keyParserDestroy);
			take(sites::GetSurfaceIndexSlot, taken.getSurfaceIndex);
			take(sites::IsStaticSlot, taken.isStatic);
			take(sites::IsAsleepSlot, taken.isAsleep);
			take(sites::SleepSlot, taken.sleep);
			take(sites::GetGameDataSlot, taken.getGameData);
			take(sites::SetCallbackFlagsSlot, taken.setCallbackFlags);
			take(sites::GetCallbackFlagsSlot, taken.getCallbackFlags);
			take(sites::SetContentsSlot, taken.setContents);
			return taken;
		}();
		return slots;
	}

	const Interfaces& PhysicsInterfaces()
	{
		static Interfaces interfaces;
		if (interfaces.physics)
			return interfaces;
		auto module = platform::FindLoadedModule("vphysics.dll");
		auto create = module ? reinterpret_cast<CreateInterfaceFn>(platform::FindExport(*module, "CreateInterface")) : nullptr;
		if (!create)
			return interfaces;
		Interfaces found{create("VPhysics031", nullptr), create("VPhysicsCollision007", nullptr),
			create("VPhysicsSurfaceProps001", nullptr)};
		if (found.physics && found.collision && found.surfaceProps)
			interfaces = found;
		return interfaces;
	}

	void* FindWorldEntity(void* const* objects, int count)
	{
		for (int i = 0; i < count; ++i)
		{
			if (!Virtual<IsStaticFn>(objects[i], PhysicsSlots().isStatic)(objects[i]))
				continue;
			auto* data = Virtual<GetGameDataFn>(objects[i], PhysicsSlots().getGameData)(objects[i]);
			if (!data)
				continue;
			auto name = platform::ClassNameOf(data);
			if (name == "CWorld" || name == "C_World")
				return data;
		}
		return nullptr;
	}
}
