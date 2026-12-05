#pragma once

class CBaseShader;
class IShaderShadow;
class IShaderDynamicAPI;

// GMX's sun on the shaders it builds (gmx/client/sun_shadows.h): the shadow atlas on sampler 15, its constants from c40,
// and toward the sun at vertex shader c250, which model shaders built with GMX_SUN read

/// Shader model 3 only
void GmxSunShadowState( IShaderShadow *pShaderShadow );

/// The atlas bound and the constants set. The sun is drawn when bDrawn and the frame has one, its colour times
/// flColourScale
void GmxSunDynamicState( CBaseShader *pShader, IShaderDynamicAPI *pShaderAPI, bool bDrawn, float flColourScale );
