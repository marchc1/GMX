#include "gmx/vphysics/static_objects.h"

#include "gmx/platform/rtti.h"

#include <windows.h>

namespace gmx::vphysics
{
	namespace
	{
		using CreateInterfaceFn = void* (*)(const char* name, int* code);
	}

	const Interfaces& PhysicsInterfaces()
	{
		static Interfaces interfaces;
		if (interfaces.physics)
			return interfaces;
		auto module = GetModuleHandleW(L"vphysics.dll");
		auto create = module ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface")) : nullptr;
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
			if (!Virtual<IsStaticFn>(objects[i], IsStaticSlot)(objects[i]))
				continue;
			auto* data = Virtual<GetGameDataFn>(objects[i], GetGameDataSlot)(objects[i]);
			if (!data)
				continue;
			auto name = platform::ClassNameOf(data);
			if (name == "CWorld" || name == "C_World")
				return data;
		}
		return nullptr;
	}
}
