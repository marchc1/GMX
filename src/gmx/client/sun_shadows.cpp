#include "gmx/client/sun_shadows.h"

#include "gmx/platform/d3d9_device_patch.h"

#include <windows.h>
#include <d3d9.h>

#include <cstring>

namespace gmx::client
{
	namespace
	{
		SunShadowFrame& Current()
		{
			static SunShadowFrame frame;
			return frame;
		}

		void (*release_)(void* api) = nullptr;
		void* releaseApi_ = nullptr;
		IDirect3DBaseTexture9* atlas_ = nullptr;
		/// What the device's pixel shader registers c40 on hold, as last set this frame
		float written_[SunRegisters][4] = {};
		bool writtenValid_ = false;
	}

	const SunShadowFrame& CurrentSunShadow()
	{
		return Current();
	}

	void SetCurrentSunShadow(const SunShadowFrame& frame)
	{
		Current() = frame;
		// held without a reference, which would stop the device resetting: found again each frame
		atlas_ = nullptr;
		writtenValid_ = false;
	}

	void ReleaseSunAtlas()
	{
		if (release_)
			release_(releaseApi_);
	}

	void SetSunAtlasRelease(void (*release)(void* api), void* api)
	{
		release_ = release;
		releaseApi_ = api;
	}

	void NoteSunAtlasBound()
	{
		auto* device = static_cast<IDirect3DDevice9*>(platform::GameDevice());
		IDirect3DBaseTexture9* bound = nullptr;
		if (!device || FAILED(device->GetTexture(15, &bound)) || !bound)
			return;
		// only a depth texture: anything else isn't the atlas
		D3DSURFACE_DESC desc{};
		bool depth = bound->GetType() == D3DRTYPE_TEXTURE && SUCCEEDED(static_cast<IDirect3DTexture9*>(bound)->GetLevelDesc(0, &desc)) &&
			desc.Format == D3DFMT_D24S8;
		bound->Release();
		if (depth)
			atlas_ = bound;
	}

	void* SunAtlasTexture()
	{
		return atlas_;
	}

	void SetSunPixelConstants(const float (&constants)[SunRegisters][4])
	{
		if (writtenValid_ && std::memcmp(written_, constants, sizeof(written_)) == 0)
			return;
		auto* device = static_cast<IDirect3DDevice9*>(platform::GameDevice());
		if (!device)
			return;
		device->SetPixelShaderConstantF(SunFirstRegister, &constants[0][0], SunRegisters);
		std::memcpy(written_, constants, sizeof(written_));
		writtenValid_ = true;
	}
}
