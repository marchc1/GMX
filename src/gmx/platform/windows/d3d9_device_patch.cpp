#include "gmx/platform/d3d9_device_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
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
#include <psapi.h>

namespace gmx::platform
{
	namespace
	{
		// vtable slots: IDirect3D9::CreateDevice, IDirect3D9Ex::CreateDeviceEx, IDirect3DDevice9::Present,
		// IDirect3DDevice9Ex::PresentEx, IDirect3DDevice9::Reset and CreateTexture, IDirect3DDevice9Ex::ResetEx
		constexpr int CreateDeviceSlot = 16;
		constexpr int CreateDeviceExSlot = 20;
		constexpr int PresentSlot = 17;
		constexpr int PresentExSlot = 121;
		constexpr int ResetSlot = 16;
		constexpr int CreateTextureSlot = 23;
		constexpr int ResetExSlot = 132;
		// and the rest of what makes resources, after CreateTexture
		constexpr int CreateVolumeTextureSlot = 24;
		constexpr int CreateCubeTextureSlot = 25;
		constexpr int CreateVertexBufferSlot = 26;
		constexpr int CreateIndexBufferSlot = 27;
		constexpr int CreateRenderTargetSlot = 28;
		constexpr int CreateDepthStencilSurfaceSlot = 29;
		constexpr int CreateOffscreenPlainSurfaceSlot = 36;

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
		using CreateTextureFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**,
			HANDLE*);
		using CreateVolumeTextureFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
			IDirect3DVolumeTexture9**, HANDLE*);
		using CreateCubeTextureFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9**,
			HANDLE*);
		using CreateVertexBufferFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
		using CreateIndexBufferFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*);
		using CreateRenderTargetFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL,
			IDirect3DSurface9**, HANDLE*);
		using CreateDepthStencilSurfaceFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL,
			IDirect3DSurface9**, HANDLE*);
		using CreateOffscreenPlainSurfaceFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9**,
			HANDLE*);

		struct State
		{
			std::mutex mutex;
			std::vector<Detour> detours;
			CreateFn create = nullptr;
			CreateExFn createEx = nullptr;
			/// COM methods' originals by where they are
			std::map<void*, void*> originals;
			std::atomic<int> frames = 0;
			std::atomic<IDirect3DDevice9*> device = nullptr;
			bool capture = false;
			std::atomic<int> resets = 0;
		};

		/// What WatchTexturesMade passes the textures made on this thread to
		thread_local const std::function<void(void* texture)>* textureWatch = nullptr;

		/// The DeviceMemoryTag of this thread's, null for none
		thread_local const char* memoryTag = nullptr;

		/// Resources still alive: how many, and their bytes in video and in system memory. Managed ones are in both
		struct Usage
		{
			long long count = 0;
			long long video = 0;
			long long system = 0;
		};

		struct Tallies
		{
			std::mutex mutex;
			std::map<std::string, Usage> tags;
			std::map<std::string, Usage> kinds;
		};

		Tallies& CurrentTallies()
		{
			static Tallies tallies;
			return tallies;
		}

		void Count(Tallies& tallies, const std::string& tag, const std::string& kind, const Usage& usage, long long sign)
		{
			std::scoped_lock lock(tallies.mutex);
			for (auto* usages : {&tallies.tags, &tallies.kinds})
			{
				const auto& key = usages == &tallies.tags ? tag : kind;
				if (key.empty())
					continue;
				auto& counted = (*usages)[key];
				counted.count += sign * usage.count;
				counted.video += sign * usage.video;
				counted.system += sign * usage.system;
			}
		}

		// {6c1d3f52-8f0b-4f7e-9a51-3b7e2d1c9a40}
		constexpr GUID TallyGuid = {0x6c1d3f52, 0x8f0b, 0x4f7e, {0x9a, 0x51, 0x3b, 0x7e, 0x2d, 0x1c, 0x9a, 0x40}};

		/// Held by a resource as its private data, released with it, taking its bytes off the tally
		class Counted final : public IUnknown
		{
		public:
			Counted(std::string tag, std::string kind, Usage usage) : tag_(std::move(tag)), kind_(std::move(kind)), usage_(usage)
			{
				Count(CurrentTallies(), tag_, kind_, usage_, 1);
			}

			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
			{
				if (!out)
					return E_POINTER;
				if (id != __uuidof(IUnknown))
				{
					*out = nullptr;
					return E_NOINTERFACE;
				}
				AddRef();
				*out = this;
				return S_OK;
			}

			ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

			ULONG STDMETHODCALLTYPE Release() override
			{
				auto left = --references_;
				if (left == 0)
				{
					Count(CurrentTallies(), tag_, kind_, usage_, -1);
					delete this;
				}
				return left;
			}

		private:
			std::atomic<ULONG> references_ = 1;
			std::string tag_;
			std::string kind_;
			Usage usage_;
		};

		const char* PoolName(D3DPOOL pool)
		{
			switch (pool)
			{
			case D3DPOOL_DEFAULT: return "default";
			case D3DPOOL_MANAGED: return "managed";
			case D3DPOOL_SYSTEMMEM: return "system";
			case D3DPOOL_SCRATCH: return "scratch";
			default: return "?";
			}
		}

		std::string FormatName(D3DFORMAT format)
		{
			switch (format)
			{
			case D3DFMT_A8R8G8B8: return "A8R8G8B8";
			case D3DFMT_X8R8G8B8: return "X8R8G8B8";
			case D3DFMT_A16B16G16R16F: return "A16B16G16R16F";
			case D3DFMT_A16B16G16R16: return "A16B16G16R16";
			case D3DFMT_DXT1: return "DXT1";
			case D3DFMT_DXT3: return "DXT3";
			case D3DFMT_DXT5: return "DXT5";
			case D3DFMT_D24S8: return "D24S8";
			case D3DFMT_D24X8: return "D24X8";
			case D3DFMT_R32F: return "R32F";
			case D3DFMT_INDEX16: return "INDEX16";
			case D3DFMT_INDEX32: return "INDEX32";
			default: break;
			}
			auto code = static_cast<std::uint32_t>(format);
			// FOURCCs as their letters
			if (code > 0xFFFF)
				return std::string{static_cast<char>(code), static_cast<char>(code >> 8), static_cast<char>(code >> 16), static_cast<char>(code >> 24)};
			return std::to_string(code);
		}

		/// Bytes of one level: compressed formats in whole 4x4 blocks
		long long LevelBytes(D3DFORMAT format, UINT width, UINT height)
		{
			auto blocks = [&](long long blockBytes) { return static_cast<long long>((width + 3) / 4) * ((height + 3) / 4) * blockBytes; };
			long long texels = static_cast<long long>(width) * height;
			switch (static_cast<std::uint32_t>(format))
			{
			case D3DFMT_DXT1:
			case MAKEFOURCC('A', 'T', 'I', '1'):
				return blocks(8);
			case D3DFMT_DXT2:
			case D3DFMT_DXT3:
			case D3DFMT_DXT4:
			case D3DFMT_DXT5:
			case MAKEFOURCC('A', 'T', 'I', '2'):
				return blocks(16);
			case MAKEFOURCC('N', 'U', 'L', 'L'):
				return 0;
			case D3DFMT_A32B32G32R32F:
				return texels * 16;
			case D3DFMT_A16B16G16R16:
			case D3DFMT_A16B16G16R16F:
			case D3DFMT_G32R32F:
			case D3DFMT_Q16W16V16U16:
				return texels * 8;
			case D3DFMT_R5G6B5:
			case D3DFMT_X1R5G5B5:
			case D3DFMT_A1R5G5B5:
			case D3DFMT_A4R4G4B4:
			case D3DFMT_X4R4G4B4:
			case D3DFMT_A8R3G3B2:
			case D3DFMT_A8L8:
			case D3DFMT_V8U8:
			case D3DFMT_L6V5U5:
			case D3DFMT_L16:
			case D3DFMT_R16F:
			case D3DFMT_D16:
			case D3DFMT_D16_LOCKABLE:
			case D3DFMT_D15S1:
				return texels * 2;
			case D3DFMT_R3G3B2:
			case D3DFMT_A8:
			case D3DFMT_L8:
			case D3DFMT_P8:
			case D3DFMT_A4L4:
				return texels;
			default:
				return texels * 4;
			}
		}

		/// Bytes of levels levels from width x height down, depth slices each
		long long ChainBytes(D3DFORMAT format, UINT width, UINT height, UINT depth, DWORD levels)
		{
			long long bytes = 0;
			for (DWORD level = 0; level < levels; ++level)
				bytes += LevelBytes(format, std::max(1u, width >> level), std::max(1u, height >> level)) * std::max(1u, depth >> level);
			return bytes;
		}

		/// Puts a resource just made on the tally, under this thread's tag and its kind
		void Tally(IDirect3DResource9* resource, const std::string& kind, long long bytes, D3DPOOL pool)
		{
			Usage usage{1, pool == D3DPOOL_SYSTEMMEM || pool == D3DPOOL_SCRATCH ? 0 : bytes, pool == D3DPOOL_DEFAULT ? 0 : bytes};
			auto* counted = new Counted(memoryTag ? memoryTag : "untagged", memoryTag ? std::format("{}: {}", memoryTag, kind) : kind, usage);
			resource->SetPrivateData(TallyGuid, counted, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
			// the resource holds it, or it goes now
			counted->Release();
		}

		std::string TextureKind(const char* type, UINT width, UINT height, UINT depth, DWORD levels, DWORD usage, D3DFORMAT format, D3DPOOL pool)
		{
			auto size = depth > 1 ? std::format("{}x{}x{}", width, height, depth) : std::format("{}x{}", width, height);
			return std::format("{} {} {} {} levels {}{}{}", type, size, FormatName(format), levels, PoolName(pool),
				usage & D3DUSAGE_RENDERTARGET ? " target" : "", usage & D3DUSAGE_DYNAMIC ? " dynamic" : "");
		}

		long long Mebibytes(long long bytes)
		{
			return (bytes + (1 << 19)) >> 20;
		}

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
			// out of GMX's switch: the device is made before any level, while GMX is off
			Detour::SwitchRole role(false);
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
			MaybeCapture(device);
			return OriginalOf<PresentFn>(device, PresentSlot)(device, source, destination, window, dirty);
		}

		HRESULT STDMETHODCALLTYPE PresentExHook(IDirect3DDevice9Ex* device, const RECT* source, const RECT* destination, HWND window,
			const RGNDATA* dirty, DWORD flags)
		{
			MaybeCapture(device);
			return OriginalOf<PresentExFn>(device, PresentExSlot)(device, source, destination, window, dirty, flags);
		}

		HRESULT STDMETHODCALLTYPE ResetHook(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters)
		{
			++Current().resets;
			return OriginalOf<ResetFn>(device, ResetSlot)(device, parameters);
		}

		HRESULT STDMETHODCALLTYPE ResetExHook(IDirect3DDevice9Ex* device, D3DPRESENT_PARAMETERS* parameters, D3DDISPLAYMODEEX* mode)
		{
			++Current().resets;
			return OriginalOf<ResetExFn>(device, ResetExSlot)(device, parameters, mode);
		}

		HRESULT STDMETHODCALLTYPE CreateTextureHook(IDirect3DDevice9* device, UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format,
			D3DPOOL pool, IDirect3DTexture9** texture, HANDLE* shared)
		{
			auto result = OriginalOf<CreateTextureFn>(device, CreateTextureSlot)(device, width, height, levels, usage, format, pool, texture, shared);
			if (FAILED(result) || !texture || !*texture)
				return result;
			auto made = (*texture)->GetLevelCount();
			Tally(*texture, TextureKind("texture", width, height, 1, made, usage, format, pool), ChainBytes(format, width, height, 1, made), pool);
			if (textureWatch)
				(*textureWatch)(*texture);
			return result;
		}

		HRESULT STDMETHODCALLTYPE CreateVolumeTextureHook(IDirect3DDevice9* device, UINT width, UINT height, UINT depth, UINT levels, DWORD usage,
			D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture9** texture, HANDLE* shared)
		{
			auto result = OriginalOf<CreateVolumeTextureFn>(device, CreateVolumeTextureSlot)(device, width, height, depth, levels, usage, format, pool,
				texture, shared);
			if (SUCCEEDED(result) && texture && *texture)
			{
				auto made = (*texture)->GetLevelCount();
				Tally(*texture, TextureKind("volume", width, height, depth, made, usage, format, pool), ChainBytes(format, width, height, depth, made),
					pool);
			}
			return result;
		}

		HRESULT STDMETHODCALLTYPE CreateCubeTextureHook(IDirect3DDevice9* device, UINT edge, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool,
			IDirect3DCubeTexture9** texture, HANDLE* shared)
		{
			auto result = OriginalOf<CreateCubeTextureFn>(device, CreateCubeTextureSlot)(device, edge, levels, usage, format, pool, texture, shared);
			if (SUCCEEDED(result) && texture && *texture)
			{
				auto made = (*texture)->GetLevelCount();
				Tally(*texture, TextureKind("cube", edge, edge, 1, made, usage, format, pool), 6 * ChainBytes(format, edge, edge, 1, made), pool);
			}
			return result;
		}

		std::string BufferKind(const char* type, DWORD usage, D3DPOOL pool)
		{
			return std::format("{} {}{}", type, PoolName(pool), usage & D3DUSAGE_DYNAMIC ? " dynamic" : "");
		}

		HRESULT STDMETHODCALLTYPE CreateVertexBufferHook(IDirect3DDevice9* device, UINT length, DWORD usage, DWORD fvf, D3DPOOL pool,
			IDirect3DVertexBuffer9** buffer, HANDLE* shared)
		{
			auto result = OriginalOf<CreateVertexBufferFn>(device, CreateVertexBufferSlot)(device, length, usage, fvf, pool, buffer, shared);
			if (SUCCEEDED(result) && buffer && *buffer)
				Tally(*buffer, BufferKind("vertex buffer", usage, pool), length, pool);
			return result;
		}

		HRESULT STDMETHODCALLTYPE CreateIndexBufferHook(IDirect3DDevice9* device, UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool,
			IDirect3DIndexBuffer9** buffer, HANDLE* shared)
		{
			auto result = OriginalOf<CreateIndexBufferFn>(device, CreateIndexBufferSlot)(device, length, usage, format, pool, buffer, shared);
			if (SUCCEEDED(result) && buffer && *buffer)
				Tally(*buffer, BufferKind("index buffer", usage, pool), length, pool);
			return result;
		}

		std::string SurfaceKind(const char* type, UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE samples, D3DPOOL pool)
		{
			return std::format("{} {}x{} {}{} {}", type, width, height, FormatName(format),
				samples > D3DMULTISAMPLE_NONMASKABLE ? std::format(" {}x", static_cast<int>(samples)) : std::string(), PoolName(pool));
		}

		long long Samples(D3DMULTISAMPLE_TYPE samples)
		{
			return samples > D3DMULTISAMPLE_NONMASKABLE ? samples : 1;
		}

		HRESULT STDMETHODCALLTYPE CreateRenderTargetHook(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE samples,
			DWORD quality, BOOL lockable, IDirect3DSurface9** surface, HANDLE* shared)
		{
			auto result = OriginalOf<CreateRenderTargetFn>(device, CreateRenderTargetSlot)(device, width, height, format, samples, quality, lockable,
				surface, shared);
			if (SUCCEEDED(result) && surface && *surface)
				Tally(*surface, SurfaceKind("target", width, height, format, samples, D3DPOOL_DEFAULT),
					LevelBytes(format, width, height) * Samples(samples), D3DPOOL_DEFAULT);
			return result;
		}

		HRESULT STDMETHODCALLTYPE CreateDepthStencilSurfaceHook(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
			D3DMULTISAMPLE_TYPE samples, DWORD quality, BOOL discard, IDirect3DSurface9** surface, HANDLE* shared)
		{
			auto result = OriginalOf<CreateDepthStencilSurfaceFn>(device, CreateDepthStencilSurfaceSlot)(device, width, height, format, samples, quality,
				discard, surface, shared);
			if (SUCCEEDED(result) && surface && *surface)
				Tally(*surface, SurfaceKind("depth", width, height, format, samples, D3DPOOL_DEFAULT), LevelBytes(format, width, height) * Samples(samples),
					D3DPOOL_DEFAULT);
			return result;
		}

		HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurfaceHook(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
			IDirect3DSurface9** surface, HANDLE* shared)
		{
			auto result = OriginalOf<CreateOffscreenPlainSurfaceFn>(device, CreateOffscreenPlainSurfaceSlot)(device, width, height, format, pool, surface,
				shared);
			if (SUCCEEDED(result) && surface && *surface)
				Tally(*surface, SurfaceKind("plain", width, height, format, D3DMULTISAMPLE_NONE, pool), LevelBytes(format, width, height), pool);
			return result;
		}

		void WatchDevice(IDirect3DDevice9* device, bool ex)
		{
			Current().device = device;
			HookOnce(device, ResetSlot, reinterpret_cast<void*>(&ResetHook));
			HookOnce(device, CreateTextureSlot, reinterpret_cast<void*>(&CreateTextureHook));
			HookOnce(device, CreateVolumeTextureSlot, reinterpret_cast<void*>(&CreateVolumeTextureHook));
			HookOnce(device, CreateCubeTextureSlot, reinterpret_cast<void*>(&CreateCubeTextureHook));
			HookOnce(device, CreateVertexBufferSlot, reinterpret_cast<void*>(&CreateVertexBufferHook));
			HookOnce(device, CreateIndexBufferSlot, reinterpret_cast<void*>(&CreateIndexBufferHook));
			HookOnce(device, CreateRenderTargetSlot, reinterpret_cast<void*>(&CreateRenderTargetHook));
			HookOnce(device, CreateDepthStencilSurfaceSlot, reinterpret_cast<void*>(&CreateDepthStencilSurfaceHook));
			HookOnce(device, CreateOffscreenPlainSurfaceSlot, reinterpret_cast<void*>(&CreateOffscreenPlainSurfaceHook));
			if (ex)
				HookOnce(device, ResetExSlot, reinterpret_cast<void*>(&ResetExHook));
			if (!Current().capture)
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
			auto* d3d = Current().create(version);
			if (d3d)
				HookOnce(d3d, CreateDeviceSlot, reinterpret_cast<void*>(&CreateDeviceHook));
			return d3d;
		}

		HRESULT WINAPI CreateExHook(UINT version, IDirect3D9Ex** d3d)
		{
			auto result = Current().createEx(version, d3d);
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

	void WatchTexturesMade(const std::function<void()>& make, const std::function<void(void* texture)>& seen)
	{
		auto* outer = textureWatch;
		textureWatch = &seen;
		make();
		textureWatch = outer;
	}

	DeviceMemoryTag::DeviceMemoryTag(const char* name) : outer_(memoryTag)
	{
		memoryTag = name;
	}

	DeviceMemoryTag::~DeviceMemoryTag()
	{
		memoryTag = outer_;
	}

	void LogDeviceMemory()
	{
		PROCESS_MEMORY_COUNTERS_EX process{};
		process.cb = sizeof(process);
		if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process), sizeof(process)))
			Log::Info("memory: the process has {} MB private, {} MB in its working set", Mebibytes(static_cast<long long>(process.PrivateUsage)),
				Mebibytes(static_cast<long long>(process.WorkingSetSize)));
		auto& tallies = CurrentTallies();
		std::vector<std::pair<std::string, Usage>> tags, kinds;
		{
			std::scoped_lock lock(tallies.mutex);
			tags.assign(tallies.tags.begin(), tallies.tags.end());
			kinds.assign(tallies.kinds.begin(), tallies.kinds.end());
		}
		auto biggest = [](const auto& a, const auto& b) { return a.second.video + a.second.system > b.second.video + b.second.system; };
		std::ranges::sort(tags, biggest);
		std::ranges::sort(kinds, biggest);
		Usage total;
		for (const auto& [tag, usage] : tags)
		{
			total.count += usage.count;
			total.video += usage.video;
			total.system += usage.system;
		}
		Log::Info("memory: the device's {} resources take {} MB of video memory, {} MB of system memory", total.count, Mebibytes(total.video),
			Mebibytes(total.system));
		for (const auto& [tag, usage] : tags)
		{
			if (usage.count > 0)
				Log::Info("memory:   {}: {} MB video, {} MB system, {} resources", tag, Mebibytes(usage.video), Mebibytes(usage.system), usage.count);
		}
		constexpr std::size_t KindsShown = 16;
		Log::Info("memory: the biggest kinds");
		for (std::size_t i = 0; i < std::min(KindsShown, kinds.size()); ++i)
		{
			const auto& [kind, usage] = kinds[i];
			if (usage.count > 0)
				Log::Info("memory:   {}: {} MB video, {} MB system, {} of them", kind, Mebibytes(usage.video), Mebibytes(usage.system), usage.count);
		}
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
