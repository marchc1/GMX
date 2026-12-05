#include "gmx/client/sun_shadows.h"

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
	}

	const SunShadowFrame& CurrentSunShadow()
	{
		return Current();
	}

	void SetCurrentSunShadow(const SunShadowFrame& frame)
	{
		Current() = frame;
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
}
