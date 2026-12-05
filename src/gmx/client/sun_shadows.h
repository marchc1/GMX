#pragma once

// The world's sun drawn by GMX_World over lightmaps that leave it out, shadowed from a depth atlas of tiles drawn from
// the sun (client/sun_tiles.h). client/bsp_insert_renderer.cpp draws the atlas and says per draw whether the faces'
// lightmaps leave the sun out.
// Plain types only: the shaders' C++ includes this beside the SDK's headers

namespace gmx::client
{
	/// Pixel shader registers c40 to c53:
	/// 0 and 1: right and up of the sun's light space in xyz, w their offsets for points in the frame
	/// 2: a point in the frame's depth in the atlas is its dot with xyz plus w
	/// 3 to 6: per level its window's first corner in xy, from the light space's origin, z 1 / a tile's side, w its texel's
	/// size
	/// 7 to 10: per level x 1 when it has a window
	/// 11: the sun in lightmap units in rgb, w 1 when it's drawn
	/// 12: toward the sun in xyz, w 1 / the atlas's side
	/// 13: x 1 to draw how lit each point is, tinted by its level, instead of the world
	/// The atlas is on sampler 15. Model shaders also take toward the sun at vertex shader register c250
	inline constexpr int SunFirstRegister = 40;
	inline constexpr int SunRegisters = 14;
	inline constexpr int SunColourRegister = 11;
	inline constexpr int SunTowardRegister = 12;

	/// The int rendering parameter that's 1 while drawing faces whose lightmaps leave the sun out
	inline constexpr int SunApartParameter = 19;

	struct SunShadowFrame
	{
		/// The depth atlas, an ITexture. Null when the sun isn't drawn
		void* atlas = nullptr;
		float constants[SunRegisters][4] = {};
	};

	/// Render thread
	const SunShadowFrame& CurrentSunShadow();
	void SetCurrentSunShadow(const SunShadowFrame& frame);

	/// Takes the atlas off the sampler the shaders read it from, before it's drawn into: drawing into a texture still bound
	/// to a sampler draws nothing. Render thread
	void ReleaseSunAtlas();
	/// What ReleaseSunAtlas calls, with api. The shaders set it the first time they draw. Render thread
	void SetSunAtlasRelease(void (*release)(void* api), void* api);

	/// The shaders have just bound the atlas to sampler 15: its IDirect3DBaseTexture9 is kept for the frame, for what draws
	/// on the device itself. Render thread
	void NoteSunAtlasBound();
	/// The atlas's IDirect3DBaseTexture9, null until the shaders bind it in the frame. Render thread
	void* SunAtlasTexture();

	/// The constants into pixel shader registers c40 on: straight to the device, as the shader API only keeps c0 to c31.
	/// Render thread
	void SetSunPixelConstants(const float (&constants)[SunRegisters][4]);
}
