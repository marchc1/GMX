#include "BaseVSShader.h"
#include "gmx_sun.h"
#include "gmx/client/sun_shadows.h"

// Two binds: the shader API skips one it thinks is bound already, which the device may not have
static void ReleaseSunAtlas( void *pApi )
{
	static_cast<IShaderDynamicAPI *>( pApi )->BindStandardTexture( SHADER_SAMPLER15, TEXTURE_BLACK );
	static_cast<IShaderDynamicAPI *>( pApi )->BindStandardTexture( SHADER_SAMPLER15, TEXTURE_WHITE );
}

void GmxSunShadowState( IShaderShadow *pShaderShadow )
{
	pShaderShadow->EnableTexture( SHADER_SAMPLER15, true );
	pShaderShadow->SetShadowDepthFiltering( SHADER_SAMPLER15 );
}

void GmxSunDynamicState( CBaseShader *pShader, IShaderDynamicAPI *pShaderAPI, bool bDrawn, float flColourScale )
{
	gmx::client::SetSunAtlasRelease( ReleaseSunAtlas, pShaderAPI );
	const gmx::client::SunShadowFrame &sun = gmx::client::CurrentSunShadow();
	float constants[gmx::client::SunRegisters][4];
	memcpy( constants, sun.constants, sizeof( constants ) );
	float *colour = constants[gmx::client::SunColourRegister];
	bool bOn = bDrawn && colour[3] > 0.0f;
	float flScale = bOn ? flColourScale : 0.0f;
	colour[0] *= flScale;
	colour[1] *= flScale;
	colour[2] *= flScale;
	colour[3] = bOn ? 1.0f : 0.0f;
	if ( bOn && sun.atlas )
	{
		pShader->BindTexture( SHADER_SAMPLER15, (ITexture *)sun.atlas );
		if ( !gmx::client::SunAtlasTexture() )
			gmx::client::NoteSunAtlasBound();
	}
	else
	{
		pShaderAPI->BindStandardTexture( SHADER_SAMPLER15, TEXTURE_WHITE );
	}
	gmx::client::SetSunPixelConstants( constants );
	const float *toSun = constants[gmx::client::SunTowardRegister];
	float toSunVs[4] = { bOn ? toSun[0] : 0.0f, bOn ? toSun[1] : 0.0f, bOn ? toSun[2] : 0.0f, 0.0f };
	pShaderAPI->SetVertexShaderConstant( 250, toSunVs, 1 );
}
