#include "gmx/client/shader_dll_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"

#include <optional>
#include <string>

namespace gmx::client
{
	namespace
	{
		// CShaderSystem, materialsystem 0x1800b8520 in 2026.09.17
		// LoadAllShaderDLLs (0x1800490c0) loads stdshader_dbg and stdshader_dx6 up to the DX level
		constexpr int LoadAllShaderDllsSlot = 3;
		// LoadShaderDLL(path) (0x18004a5f0), which loads it as a base DLL, not a mod one
		constexpr int LoadShaderDllSlot = 7;

		using LoadAllShaderDllsFn = void (*)(void* shaderSystem);
		using LoadShaderDllFn = bool (*)(void* shaderSystem, const char* fullPath);

		struct State
		{
			std::optional<Detour> detour;
			LoadAllShaderDllsFn original = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void LoadAllShaderDllsHook(void* shaderSystem)
		{
			Current().original(shaderSystem);
			if (platform::HasLaunchOption(StockShadersOption))
				return;

			auto path = platform::ThisModulePath().string();
			auto load = reinterpret_cast<LoadShaderDllFn>((*reinterpret_cast<void***>(shaderSystem))[LoadShaderDllSlot]);
			if (load(shaderSystem, path.c_str()))
				Log::Info("shaders: {} loaded as a shader DLL", path);
			else
				Log::Error("shaders: materialsystem couldn't load {} as a shader DLL", path);
		}
	}

	std::expected<void, std::string> ShaderDllPatch::Apply(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CShaderSystem");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto& state = Current();
		auto detour = Detour::Create(reinterpret_cast<void*>((*vtable)[LoadAllShaderDllsSlot]),
			reinterpret_cast<void*>(&LoadAllShaderDllsHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<LoadAllShaderDllsFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
