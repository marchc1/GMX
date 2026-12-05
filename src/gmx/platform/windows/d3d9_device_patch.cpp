#include "gmx/platform/d3d9_device_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <d3d9.h>

namespace gmx::platform
{
	namespace
	{
		// vtable slots: IDirect3D9::CreateDevice, IDirect3D9Ex::CreateDeviceEx, IDirect3DDevice9::Present,
		// IDirect3DDevice9Ex::PresentEx
		constexpr int CreateDeviceSlot = 16;
		constexpr int CreateDeviceExSlot = 20;
		constexpr int PresentSlot = 17;
		constexpr int PresentExSlot = 121;
		// IDirect3DDevice9::Reset, IDirect3DDevice9Ex::ResetEx
		constexpr int ResetSlot = 16;
		constexpr int ResetExSlot = 132;

		// how often to look for a request
		constexpr int FramesPerCheck = 30;

		using CreateFn = IDirect3D9* (WINAPI*)(UINT);
		using CreateExFn = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);
		using CreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
			IDirect3DDevice9**);
		using CreateDeviceExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9Ex*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*,
			D3DDISPLAYMODEEX*, IDirect3DDevice9Ex**);
		using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
		using PresentExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
		using ResetFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
		using ResetExFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);

		struct State
		{
			std::mutex mutex;
			std::vector<Detour> detours;
			CreateFn create = nullptr;
			CreateExFn createEx = nullptr;
			/// COM methods' originals by where they are: the system's D3D9 and DXVK's are different code
			std::map<void*, void*> originals;
			std::atomic<int> frames = 0;
			std::atomic<IDirect3DDevice9*> device = nullptr;
			std::atomic<int> resets = 0;
			bool capture = false;
			std::vector<std::function<void(void*)>> beforePresent;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void* Slot(void* object, int slot)
		{
			return (*static_cast<void***>(object))[slot];
		}

		/// Detours a COM method the first time an object with it shows up
		void HookOnce(void* object, int slot, void* replacement)
		{
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			auto* target = Slot(object, slot);
			if (state.originals.contains(target))
				return;
			auto detour = Detour::Create(target, replacement);
			if (!detour)
			{
				Log::Error("d3d9 device: {}", detour.error());
				return;
			}
			auto* original = detour->Original<void*>();
			if (auto enabled = detour->Enable(); !enabled)
			{
				Log::Error("d3d9 device: {}", enabled.error());
				return;
			}
			state.originals[target] = original;
			state.detours.push_back(std::move(*detour));
		}

		/// The original of object's method at slot, which HookOnce detoured
		template <class Fn>
		Fn OriginalOf(void* object, int slot)
		{
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			return reinterpret_cast<Fn>(state.originals.at(Slot(object, slot)));
		}

		/// DXVK's D3D9, which the launcher loads with -gmx_dxvk
		HMODULE Dxvk()
		{
			static HMODULE module = GetModuleHandleW(L"dxvk_d3d9.dll");
			return module;
		}

		/// DXVK's Vulkan loader clears the DLL directory the launcher set, which the engine's bare LoadLibrary of
		/// html_chromium.dll needs: it's set again after
		void RestoreDllDirectory()
		{
			SetDllDirectoryW(ThisModulePath().parent_path().c_str());
		}

		/// Whether shaderapidx9, the game's renderer, is among the callers. Not just the nearest: the Steam overlay's hooks
		/// call through
		bool FromShaderApi()
		{
			auto* shaderApi = GetModuleHandleW(L"shaderapidx9.dll");
			if (!shaderApi)
				return false;
			void* frames[16]{};
			auto count = RtlCaptureStackBackTrace(1, 16, frames, nullptr);
			for (USHORT i = 0; i < count; ++i)
			{
				HMODULE module = nullptr;
				GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					static_cast<LPCWSTR>(frames[i]), &module);
				if (module == shaderApi)
					return true;
			}
			return false;
		}

		std::filesystem::path RequestPath()
		{
			return ThisModulePath().replace_filename("gmx_capture.request");
		}

		/// 32-bit top-down BMP of BGRX rows
		bool WriteBmp(const std::filesystem::path& path, const D3DLOCKED_RECT& locked, UINT width, UINT height)
		{
			BITMAPINFOHEADER info{};
			info.biSize = sizeof(info);
			info.biWidth = static_cast<LONG>(width);
			info.biHeight = -static_cast<LONG>(height);
			info.biPlanes = 1;
			info.biBitCount = 32;
			info.biCompression = BI_RGB;
			auto rowBytes = width * 4;
			BITMAPFILEHEADER file{};
			file.bfType = 0x4D42;
			file.bfOffBits = sizeof(file) + sizeof(info);
			file.bfSize = file.bfOffBits + rowBytes * height;

			std::ofstream out(path, std::ios::binary);
			if (!out)
				return false;
			out.write(reinterpret_cast<const char*>(&file), sizeof(file));
			out.write(reinterpret_cast<const char*>(&info), sizeof(info));
			auto* rows = static_cast<const char*>(locked.pBits);
			for (UINT y = 0; y < height; ++y)
				out.write(rows + y * locked.Pitch, rowBytes);
			return static_cast<bool>(out);
		}

		void Capture(IDirect3DDevice9* device, const std::filesystem::path& path)
		{
			IDirect3DSurface9* back = nullptr;
			if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)))
				return Log::Error("frame capture: no back buffer");
			D3DSURFACE_DESC desc{};
			back->GetDesc(&desc);

			// a multisampled back buffer is resolved first
			IDirect3DSurface9* source = back;
			IDirect3DSurface9* resolved = nullptr;
			if (desc.MultiSampleType != D3DMULTISAMPLE_NONE &&
				SUCCEEDED(device->CreateRenderTarget(desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &resolved, nullptr)) &&
				SUCCEEDED(device->StretchRect(back, nullptr, resolved, nullptr, D3DTEXF_NONE)))
				source = resolved;

			IDirect3DSurface9* memory = nullptr;
			bool written = false;
			if (SUCCEEDED(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &memory, nullptr)) &&
				SUCCEEDED(device->GetRenderTargetData(source, memory)))
			{
				D3DLOCKED_RECT locked{};
				if (SUCCEEDED(memory->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
				{
					written = WriteBmp(path, locked, desc.Width, desc.Height);
					memory->UnlockRect();
				}
			}
			if (memory)
				memory->Release();
			if (resolved)
				resolved->Release();
			back->Release();
			if (written)
				Log::Info("frame capture: {}x{} to {}", desc.Width, desc.Height, path.string());
			else
				Log::Error("frame capture: couldn't read the back buffer (format {})", static_cast<int>(desc.Format));
		}

		void MaybeCapture(IDirect3DDevice9* device)
		{
			if (++Current().frames % FramesPerCheck != 0)
				return;
			auto request = RequestPath();
			std::error_code error;
			if (!std::filesystem::exists(request, error))
				return;
			std::filesystem::path out;
			{
				std::ifstream in(request);
				std::string line;
				if (std::getline(in, line) && !line.empty())
					out = line;
			}
			std::filesystem::remove(request, error);
			if (out.empty())
				out = ThisModulePath().replace_filename("gmx_capture.bmp");
			Capture(device, out);
		}

		HRESULT STDMETHODCALLTYPE PresentHook(IDirect3DDevice9* device, const RECT* source, const RECT* destination, HWND window,
			const RGNDATA* dirty)
		{
			for (const auto& work : Current().beforePresent)
				work(device);
			if (Current().capture)
				MaybeCapture(device);
			return OriginalOf<PresentFn>(device, PresentSlot)(device, source, destination, window, dirty);
		}

		HRESULT STDMETHODCALLTYPE PresentExHook(IDirect3DDevice9Ex* device, const RECT* source, const RECT* destination, HWND window,
			const RGNDATA* dirty, DWORD flags)
		{
			for (const auto& work : Current().beforePresent)
				work(device);
			if (Current().capture)
				MaybeCapture(device);
			return OriginalOf<PresentExFn>(device, PresentExSlot)(device, source, destination, window, dirty, flags);
		}

		HRESULT STDMETHODCALLTYPE ResetHook(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters)
		{
			auto result = OriginalOf<ResetFn>(device, ResetSlot)(device, parameters);
			if (SUCCEEDED(result))
				++Current().resets;
			return result;
		}

		HRESULT STDMETHODCALLTYPE ResetExHook(IDirect3DDevice9Ex* device, D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode)
		{
			auto result = OriginalOf<ResetExFn>(device, ResetExSlot)(device, parameters, mode);
			if (SUCCEEDED(result))
				++Current().resets;
			return result;
		}

		void WatchDevice(IDirect3DDevice9* device, bool ex)
		{
			Current().device = device;
			HookOnce(device, ResetSlot, reinterpret_cast<void*>(&ResetHook));
			if (ex)
				HookOnce(device, ResetExSlot, reinterpret_cast<void*>(&ResetExHook));
			if (!Current().capture && Current().beforePresent.empty())
				return;
			HookOnce(device, PresentSlot, reinterpret_cast<void*>(&PresentHook));
			if (ex)
				HookOnce(device, PresentExSlot, reinterpret_cast<void*>(&PresentExHook));
		}

		HRESULT STDMETHODCALLTYPE CreateDeviceHook(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags,
			D3DPRESENT_PARAMETERS* parameters, IDirect3DDevice9** device)
		{
			auto result = OriginalOf<CreateDeviceFn>(d3d, CreateDeviceSlot)(d3d, adapter, type, window, flags, parameters, device);
			if (SUCCEEDED(result) && device && *device && FromShaderApi())
				WatchDevice(*device, false);
			return result;
		}

		HRESULT STDMETHODCALLTYPE CreateDeviceExHook(IDirect3D9Ex* d3d, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags,
			D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode, IDirect3DDevice9Ex** device)
		{
			auto result = OriginalOf<CreateDeviceExFn>(d3d, CreateDeviceExSlot)(d3d, adapter, type, window, flags, parameters, mode, device);
			if (SUCCEEDED(result) && device && *device && FromShaderApi())
				WatchDevice(*device, true);
			return result;
		}

		IDirect3D9* WINAPI CreateHook(UINT version)
		{
			auto create = Current().create;
			bool toDxvk = Dxvk() && FromShaderApi();
			if (toDxvk)
				create = reinterpret_cast<CreateFn>(GetProcAddress(Dxvk(), "Direct3DCreate9"));
			auto* d3d = create(version);
			if (toDxvk)
				RestoreDllDirectory();
			if (d3d)
				HookOnce(d3d, CreateDeviceSlot, reinterpret_cast<void*>(&CreateDeviceHook));
			return d3d;
		}

		HRESULT WINAPI CreateExHook(UINT version, IDirect3D9Ex** d3d)
		{
			auto createEx = Current().createEx;
			bool toDxvk = Dxvk() && FromShaderApi();
			if (toDxvk)
				createEx = reinterpret_cast<CreateExFn>(GetProcAddress(Dxvk(), "Direct3DCreate9Ex"));
			auto result = createEx(version, d3d);
			if (toDxvk)
				RestoreDllDirectory();
			if (SUCCEEDED(result) && d3d && *d3d)
			{
				HookOnce(*d3d, CreateDeviceSlot, reinterpret_cast<void*>(&CreateDeviceHook));
				HookOnce(*d3d, CreateDeviceExSlot, reinterpret_cast<void*>(&CreateDeviceExHook));
			}
			return result;
		}
	}

	void* GameDevice()
	{
		return Current().device.load();
	}

	int DeviceResets()
	{
		return Current().resets.load();
	}

	void BeforePresent(std::function<void(void* device)> work)
	{
		Current().beforePresent.push_back(std::move(work));
	}

	std::expected<void, std::string> D3D9DevicePatch::Apply(const ModuleImage& image)
	{
		auto& state = Current();
		state.capture = capture_;
		auto hook = [&](const char* name, void* replacement, void** original) -> std::expected<void, std::string> {
			auto* target = FindExport(image, name);
			if (!target)
				return std::unexpected(std::format("{} doesn't export {}", image.name, name));
			auto detour = Detour::Create(target, replacement);
			if (!detour)
				return std::unexpected(detour.error());
			*original = detour->Original<void*>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detours.push_back(std::move(*detour));
			return {};
		};
		if (auto hooked = hook("Direct3DCreate9", reinterpret_cast<void*>(&CreateHook), reinterpret_cast<void**>(&state.create)); !hooked)
			return hooked;
		return hook("Direct3DCreate9Ex", reinterpret_cast<void*>(&CreateExHook), reinterpret_cast<void**>(&state.createEx));
	}
}
