#include "gmx/client/sun_shadows.h"

#include "gmx/platform/d3d9_device_patch.h"

#include <windows.h>
#include <d3d9.h>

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
		if (!device || FAILED(device->GetTexture(14, &bound)) || !bound)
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
}
