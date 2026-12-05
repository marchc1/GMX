#include "gmx/client/shader_api_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/d3d9_device_patch.h"
#include "gmx/platform/rtti.h"
#include "gmx/platform/process.h"
#include "gmx/shaders/embedded_sources.h"
#include "gmx/shaders/shader_cache.h"
#include "gmx/shaders/shader_compiler.h"

#include <windows.h>

#include <d3d9.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gmx::client
{
	namespace
	{
		// CShaderManager, shaderapidx9 vtable 0x180081948 in 2026.09.17
		// CreateVertexShader(name, staticIndex, debugLabel) 0x1800340d0 and CreatePixelShader 0x180033ef0. They look up
		// (name, static index), else add a lookup and fill it with LoadAndCreateShaders
		constexpr int CreateVertexShaderSlot = 3;
		constexpr int CreatePixelShaderSlot = 6;
		// CreatePixelShader's call to LoadAndCreateShaders(this, lookup, bVertexShader = false, debugLabel), 0x180034d40
		constexpr std::string_view LoadCallPattern = "4C 8B CD 45 33 C0 48 8B D0 48 8B CE 48 8B D8 E8";
		constexpr std::size_t CreatePixelShaderSize = 0x100;

		constexpr std::string_view Prefix = "gmx_";

		// ShaderLookup_t, as LoadAndCreateShaders fills it
		struct ShaderLookup
		{
			std::uint16_t name;
			std::uint16_t unused;
			std::int32_t staticIndex;
			std::int32_t count;
			std::int32_t created;
			void** hardwareShaders;
			void* creationData;
			std::int32_t flags;
			std::int32_t refCount;
			void* fileCache;
		};
		static_assert(offsetof(ShaderLookup, hardwareShaders) == 0x10);
		static_assert(offsetof(ShaderLookup, flags) == 0x20);
		static_assert(offsetof(ShaderLookup, fileCache) == 0x28);
		constexpr std::int32_t LookupFailed = 2;

		using CreateShaderFn = std::uintptr_t (*)(void* manager, const char* name, int staticIndex, const char* debugLabel);
		using LoadAndCreateShadersFn = bool (*)(void* manager, ShaderLookup* lookup, bool vertex, const char* debugLabel);

		struct State
		{
			std::optional<Detour> createVertex;
			std::optional<Detour> createPixel;
			std::optional<Detour> loadAndCreate;
			CreateShaderFn originalCreateVertex = nullptr;
			CreateShaderFn originalCreatePixel = nullptr;
			LoadAndCreateShadersFn originalLoadAndCreate = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// The model shaders built with GMX_SUN, which shadow the sun: their C++ sets its constants (stdshaders/gmx_sun.h)
		constexpr std::array<std::string_view, 6> SunShaders = {"skin_vs30", "skin_ps30", "vertexlit_and_unlit_generic_vs30",
			"vertexlit_and_unlit_generic_ps30", "vertexlit_and_unlit_generic_bump_vs30", "vertexlit_and_unlit_generic_bump_ps30"};

		shaders::ShaderCompiler& Compiler()
		{
			static shaders::ShaderCompiler compiler(shaders::EmbeddedSources(), [](std::string_view shaderName) {
				std::vector<std::pair<std::string, std::string>> extra;
				if (std::ranges::find(SunShaders, shaderName) != SunShaders.end())
					extra.emplace_back("GMX_SUN", "1");
				return extra;
			});
			return compiler;
		}

		// gmx_cache/shaders beside gmx.dll. A new GMX build or compiler starts a new cache
		constexpr std::uint64_t CacheFormat = 1;

		const shaders::ShaderCache& Cache()
		{
			static const shaders::ShaderCache cache = [] {
				std::string sunShaders;
				for (auto name : SunShaders)
					sunShaders += std::format(" {}", name);
				std::uint64_t version = shaders::Hash(std::format("{} {} {}{}", CacheFormat, shaders::EmbeddedSourcesHash(),
					shaders::ShaderCompiler::CompilerVersion(), sunShaders));
				shaders::ShaderCache made(platform::ThisModulePath().replace_filename("gmx_cache") / "shaders", version);
				made.RemoveOtherVersions();
				Log::Info("shaders: cache in {}", made.Directory().string());
				return made;
			}();
			return cache;
		}

		// the gmx_* shader this thread is creating, between Create*Shader and the LoadAndCreateShaders it calls
		thread_local const char* creating = nullptr;

		bool IsGmxShader(const char* name)
		{
			return name && std::string_view(name).starts_with(Prefix);
		}

		// shaderapidx9 frees the hardware shader array with tier0's allocator
		void* TierAlloc(std::size_t size)
		{
			using AllocFn = void* (*)(void* memAlloc, std::size_t size);
			static void* memAlloc = [] {
				auto* exported = reinterpret_cast<void**>(GetProcAddress(GetModuleHandleW(L"tier0.dll"), "g_pMemAlloc"));
				return exported ? *exported : nullptr;
			}();
			if (!memAlloc)
				return nullptr;
			// IMemAlloc::Alloc( size_t ), slot 1
			return reinterpret_cast<AllocFn>((*reinterpret_cast<void***>(memAlloc))[1])(memAlloc, size);
		}

		bool CompileLookup(ShaderLookup* lookup, bool vertex)
		{
			std::string_view name = std::string_view(creating).substr(Prefix.size());
			auto start = std::chrono::steady_clock::now();
			// unsigned, like shaderapidx9 divides it: big shaders' static indexes pass 2^31
			std::int64_t staticIndex = static_cast<std::uint32_t>(lookup->staticIndex);
			auto compiled = Cache().Load(name, staticIndex);
			bool cached = compiled.has_value();
			if (!cached)
			{
				auto fresh = Compiler().CompileStatic(name, staticIndex);
				if (!fresh)
				{
					Log::Error("shaders: {}", fresh.error());
					lookup->flags |= LookupFailed;
					return false;
				}
				Cache().Store(name, staticIndex, *fresh);
				compiled = std::move(*fresh);
			}

			auto* device = static_cast<IDirect3DDevice9*>(platform::GameDevice());
			int count = static_cast<int>(compiled->dynamics.size());
			auto** shaders = static_cast<void**>(TierAlloc(sizeof(void*) * count));
			if (!device || !shaders)
			{
				Log::Error("shaders: {} has no device or memory to create in", creating);
				lookup->flags |= LookupFailed;
				return false;
			}

			int created = 0;
			for (int i = 0; i < count; i++)
			{
				shaders[i] = nullptr;
				const auto& code = compiled->dynamics[i];
				if (code.empty())
					continue;
				auto* function = reinterpret_cast<const DWORD*>(code.data());
				HRESULT result = vertex
					? device->CreateVertexShader(function, reinterpret_cast<IDirect3DVertexShader9**>(&shaders[i]))
					: device->CreatePixelShader(function, reinterpret_cast<IDirect3DPixelShader9**>(&shaders[i]));
				if (FAILED(result))
				{
					Log::Error("shaders: D3D refused {} static {} dynamic {} ({:#x})", creating, lookup->staticIndex, i,
						static_cast<unsigned>(result));
					shaders[i] = nullptr;
					continue;
				}
				created++;
			}

			lookup->count = count;
			lookup->created = created;
			lookup->hardwareShaders = shaders;
			lookup->creationData = nullptr;
			lookup->fileCache = nullptr;

			auto took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			Log::Info("shaders: {} static {} {}, {} of {} combos in {:.0f} ms", creating, staticIndex, cached ? "from cache" : "compiled",
				created, count, took);
			return true;
		}

		bool LoadAndCreateShadersHook(void* manager, ShaderLookup* lookup, bool vertex, const char* debugLabel)
		{
			if (!creating)
				return Current().originalLoadAndCreate(manager, lookup, vertex, debugLabel);
			return CompileLookup(lookup, vertex);
		}

		std::uintptr_t Create(CreateShaderFn original, void* manager, const char* name, int staticIndex, const char* debugLabel)
		{
			if (!IsGmxShader(name))
				return original(manager, name, staticIndex, debugLabel);

			creating = name;
			auto handle = original(manager, name, staticIndex, debugLabel);
			creating = nullptr;
			return handle;
		}

		std::uintptr_t CreateVertexShaderHook(void* manager, const char* name, int staticIndex, const char* debugLabel)
		{
			return Create(Current().originalCreateVertex, manager, name, staticIndex, debugLabel);
		}

		std::uintptr_t CreatePixelShaderHook(void* manager, const char* name, int staticIndex, const char* debugLabel)
		{
			return Create(Current().originalCreatePixel, manager, name, staticIndex, debugLabel);
		}

		std::expected<Detour, std::string> Hook(std::uintptr_t target, void* replacement, void** original)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), replacement);
			if (!detour)
				return std::unexpected(detour.error());
			*original = detour->Original<void*>();
			if (auto enabled = detour->Enable(); !enabled)
				return std::unexpected(enabled.error());
			return std::move(*detour);
		}
	}

	std::expected<void, std::string> ShaderApiPatch::Apply(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CShaderManager");
		if (!vtable)
			return std::unexpected(vtable.error());
		std::uintptr_t createVertex = (*vtable)[CreateVertexShaderSlot];
		std::uintptr_t createPixel = (*vtable)[CreatePixelShaderSlot];

		auto pattern = Signature::Parse(LoadCallPattern);
		if (!pattern)
			return std::unexpected(pattern.error());
		auto call = pattern->FindUnique({reinterpret_cast<const std::byte*>(createPixel), CreatePixelShaderSize});
		if (!call)
			return std::unexpected("LoadAndCreateShaders call: " + call.error());
		auto loadAndCreate = CallTarget(createPixel + *call + pattern->Size() - 1);
		if (!loadAndCreate)
			return std::unexpected(loadAndCreate.error());

		auto& state = Current();
		auto load = Hook(*loadAndCreate, reinterpret_cast<void*>(&LoadAndCreateShadersHook),
			reinterpret_cast<void**>(&state.originalLoadAndCreate));
		if (!load)
			return std::unexpected(load.error());
		state.loadAndCreate = std::move(*load);

		auto vertex = Hook(createVertex, reinterpret_cast<void*>(&CreateVertexShaderHook), reinterpret_cast<void**>(&state.originalCreateVertex));
		if (!vertex)
			return std::unexpected(vertex.error());
		state.createVertex = std::move(*vertex);

		auto pixel = Hook(createPixel, reinterpret_cast<void*>(&CreatePixelShaderHook), reinterpret_cast<void**>(&state.originalCreatePixel));
		if (!pixel)
			return std::unexpected(pixel.error());
		state.createPixel = std::move(*pixel);
		return {};
	}
}
