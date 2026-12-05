#include "gmx/client/sun_shadow_pass.h"

#include "gmx/client/render_thread.h"
#include "gmx/client/sun_shadows.h"
#include "gmx/log.h"
#include "gmx/platform/d3d9_device_patch.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>

namespace gmx::client
{
	namespace
	{
		// Slots in 2026.09.17

		// IMaterialSystem
		constexpr int FindMaterialSlot = 71;
		/// BeginRenderTargetAllocation and EndRenderTargetAllocation
		constexpr int BeginTargetsSlot = 82;
		constexpr int EndTargetsSlot = 83;
		/// CreateNamedRenderTargetTextureEx2(name, width, height, sizeMode, format, depth, textureFlags, targetFlags). It
		/// makes none outside Begin and EndRenderTargetAllocation (materialsystem.dll 0x180019c50 in 2026.09.17)
		constexpr int CreateTargetSlot = 87;
		// IMatRenderContext
		constexpr int BindSlot = 7;
		constexpr int ClearBuffersSlot = 10;
		constexpr int MatrixModeSlot = 18;
		constexpr int PushMatrixSlot = 19;
		constexpr int PopMatrixSlot = 20;
		/// LoadMatrix(const VMatrix&)
		constexpr int LoadMatrixSlot = 22;
		constexpr int LoadIdentitySlot = 29;
		/// PushRenderTargetAndViewport(texture, depthTexture, x, y, width, height)
		constexpr int PushTargetSlot = 103;
		constexpr int PopTargetSlot = 107;
		constexpr int ShadowDepthBiasSlot = 153;

		constexpr int MaterialView = 0;
		constexpr int MaterialProjection = 1;
		constexpr int MaterialModel = 10;

		// ImageFormat
		constexpr int Rgba8888 = 0;
		/// D3DFMT_D24S8, compared when sampled
		constexpr int NvDst24 = 31;
		/// A colour target with no memory, beside a depth one
		constexpr int NvNull = 36;
		constexpr int SizeOffscreen = 5;
		constexpr int DepthNone = 2;
		/// TEXTUREFLAGS clamped, no mips or LOD
		constexpr unsigned AtlasFlags = 0x4 | 0x8 | 0x100 | 0x200;

		constexpr const char* AtlasName = "_rt_GmxSunAtlas";
		constexpr const char* ColourName = "_rt_GmxSunAtlasColour";
		/// The engine's, for shadow depth without alpha test or culling
		constexpr const char* DepthMaterial = "__DepthWrite00";
		/// Tiles drawn again in a frame because what casts into them changed
		constexpr int ChangedTilesPerFrame = 4;

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}

		struct Formats
		{
			int depth = -1;
			int colour = Rgba8888;
		};

		/// What the device can draw the atlas in. Depth -1 when it has no depth texture shadows are compared from
		Formats AtlasFormats()
		{
			Formats formats;
			auto* device = static_cast<IDirect3DDevice9*>(platform::GameDevice());
			IDirect3D9* d3d = nullptr;
			if (!device || FAILED(device->GetDirect3D(&d3d)))
				return formats;
			D3DDEVICE_CREATION_PARAMETERS created{};
			D3DDISPLAYMODE mode{};
			if (SUCCEEDED(device->GetCreationParameters(&created)) && SUCCEEDED(d3d->GetAdapterDisplayMode(created.AdapterOrdinal, &mode)))
			{
				if (SUCCEEDED(d3d->CheckDeviceFormat(created.AdapterOrdinal, created.DeviceType, mode.Format, D3DUSAGE_DEPTHSTENCIL,
						D3DRTYPE_TEXTURE, D3DFMT_D24S8)))
					formats.depth = NvDst24;
				if (SUCCEEDED(d3d->CheckDeviceFormat(created.AdapterOrdinal, created.DeviceType, mode.Format, D3DUSAGE_RENDERTARGET,
						D3DRTYPE_SURFACE, static_cast<D3DFORMAT>(MAKEFOURCC('N', 'U', 'L', 'L')))))
					formats.colour = NvNull;
			}
			d3d->Release();
			return formats;
		}
	}

	bool SunShadowPass::Prepare(void* materials)
	{
		if (tried_)
			return atlas_ != nullptr;
		if (!platform::GameDevice())
			return false;
		tried_ = true;
		auto formats = AtlasFormats();
		if (formats.depth < 0)
		{
			Log::Warning("sun shadows: the GPU has no depth textures to compare shadows from, the sun is drawn without them");
			return false;
		}
		using CreateFn = void* (*)(void*, const char*, int, int, int, int, int, unsigned, unsigned);
		Virtual<void (*)(void*)>(materials, BeginTargetsSlot)(materials);
		atlas_ = Virtual<CreateFn>(materials, CreateTargetSlot)(materials, AtlasName, SunAtlasTexels, SunAtlasTexels, SizeOffscreen,
			formats.depth, DepthNone, AtlasFlags, 0);
		colour_ = Virtual<CreateFn>(materials, CreateTargetSlot)(materials, ColourName, SunAtlasTexels, SunAtlasTexels, SizeOffscreen,
			formats.colour, DepthNone, AtlasFlags, 0);
		Virtual<void (*)(void*)>(materials, EndTargetsSlot)(materials);
		material_ = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(materials, FindMaterialSlot)(materials,
			DepthMaterial, "Other textures", true, nullptr);
		if (!atlas_ || !colour_ || !material_)
		{
			Log::Error("sun shadows: the atlas wasn't made ({}{}{}), the sun is drawn without them", atlas_ ? "" : "no depth target ",
				colour_ ? "" : "no colour target ", material_ ? "" : "no depth material");
			atlas_ = nullptr;
			return false;
		}
		Log::Info("sun shadows: {} levels of {} by {} tiles of {} texels, {} colour", SunLevels, SunWindowTiles, SunWindowTiles,
			SunTileTexels, formats.colour == NvNull ? "a null" : "an RGBA");
		return true;
	}

	void SunShadowPass::Forget()
	{
		windows_ = {};
		windowSignatures_ = {};
		slots_ = {};
		basis_.reset();
	}

	SunShadowPass::Slot& SunShadowPass::SlotOf(const SunTile& tile)
	{
		auto wrapped = [](std::int64_t value) {
			auto at = value % SunWindowTiles;
			return static_cast<std::size_t>(at < 0 ? at + SunWindowTiles : at);
		};
		return slots_[static_cast<std::size_t>(tile.level)][wrapped(tile.y) * SunWindowTiles + wrapped(tile.x)];
	}

	void SunShadowPass::Update(void* context, const std::optional<math::Vector3d>& sunDirection, const math::Vector3d& sun,
		const math::Vector3d& eye, const math::Vector3d& frame, const SignatureFn& signature, const CastersFn& casters)
	{
		SunShadowFrame published;
		// a reset device lost the atlas
		if (int resets = platform::DeviceResets(); resets != resets_)
		{
			resets_ = resets;
			Forget();
		}
		if (sunDirection)
		{
			auto basis = SunBasis::Of(*sunDirection);
			if (basis_ != basis)
			{
				Forget();
				basis_ = basis;
			}
			if (atlas_)
			{
				// tiles new to a window are drawn at once. Those whose casters changed take turns, a few a frame
				int redraws = ChangedTilesPerFrame;
				for (int level = 0; level < SunLevels; ++level)
				{
					auto at = static_cast<std::size_t>(level);
					auto window = WindowAround(basis, level, eye, windows_[at]);
					auto holds = signature(basis, SquareOf(level, window));
					bool changed = holds != windowSignatures_[at];
					bool checked = true;
					for (std::int64_t y = window.y; y < window.y + SunWindowTiles; ++y)
					{
						for (std::int64_t x = window.x; x < window.x + SunWindowTiles; ++x)
						{
							SunTile tile{level, x, y};
							auto& slot = SlotOf(tile);
							if (slot.tile != tile)
							{
								slot.signature = signature(basis, SquareOf(tile));
								Draw(context, tile, frame, casters);
								slot.tile = tile;
								continue;
							}
							if (!changed)
								continue;
							if (redraws == 0)
							{
								checked = false;
								continue;
							}
							auto now = signature(basis, SquareOf(tile));
							if (now == slot.signature)
								continue;
							slot.signature = now;
							Draw(context, tile, frame, casters);
							--redraws;
						}
					}
					windows_[at] = window;
					if (checked)
						windowSignatures_[at] = holds;
				}
			}
			published.atlas = atlas_;
			FillSunConstants(published.constants, basis, windows_, frame, sun, debug);
		}
		QueueOnRenderThread([published] { SetCurrentSunShadow(published); });
	}

	void SunShadowPass::Draw(void* context, const SunTile& tile, const math::Vector3d& frame, const CastersFn& casters)
	{
		auto* c = context;
		QueueOnRenderThread([] { ReleaseSunAtlas(); });
		auto clip = SunTileClip(*basis_, tile, frame);
		auto [x, y] = SunTileSlot(tile);
		Virtual<void (*)(void*, void*, void*, int, int, int, int)>(c, PushTargetSlot)(c, colour_, atlas_, x, y, SunTileTexels, SunTileTexels);
		Virtual<void (*)(void*, bool, bool, bool)>(c, ClearBuffersSlot)(c, false, true, false);
		for (int mode : {MaterialView, MaterialProjection, MaterialModel})
		{
			Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, mode);
			Virtual<void (*)(void*)>(c, PushMatrixSlot)(c);
			if (mode == MaterialProjection)
				Virtual<void (*)(void*, const float*)>(c, LoadMatrixSlot)(c, clip.data());
			else
				Virtual<void (*)(void*)>(c, LoadIdentitySlot)(c);
		}
		Virtual<void (*)(void*, float, float)>(c, ShadowDepthBiasSlot)(c, 0.0f, 0.0f);
		Virtual<void (*)(void*, void*, void*)>(c, BindSlot)(c, material_, nullptr);
		casters(c, *basis_, SquareOf(tile), clip, {x, y, SunTileTexels, SunTileTexels});
		for (int mode : {MaterialModel, MaterialProjection, MaterialView})
		{
			Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, mode);
			Virtual<void (*)(void*)>(c, PopMatrixSlot)(c);
		}
		Virtual<void (*)(void*)>(c, PopTargetSlot)(c);
		++draws;
	}
}
