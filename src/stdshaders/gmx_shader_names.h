// Force included into the stdshaders gmx.dll builds. Their vertex and pixel shaders are asked for as gmx_<name>, which
// GMX compiles at run time (client/shader_api_patch.h) instead of reading the game's .vcs
#pragma once

#include "shaderlib/cshader.h"

#undef SET_STATIC_PIXEL_SHADER
#define SET_STATIC_PIXEL_SHADER( shader ) \
	int staticpixshader_ ## shader ## _missingcurlybraces = 0; \
	NOTE_UNUSED( staticpixshader_ ## shader ## _missingcurlybraces ); \
	int psh_testAllCombos = shaderStaticTest_ ## shader; \
	NOTE_UNUSED( psh_testAllCombos ); \
	NOTE_UNUSED( psh ## shader ); \
	pShaderShadow->SetPixelShader( "gmx_" #shader, _pshIndex.GetIndex() )

#undef SET_STATIC_VERTEX_SHADER
#define SET_STATIC_VERTEX_SHADER( shader ) \
	int staticvertshader_ ## shader ## _missingcurlybraces = 0; \
	NOTE_UNUSED( staticvertshader_ ## shader ## _missingcurlybraces ); \
	int vsh_testAllCombos = shaderStaticTest_ ## shader; \
	NOTE_UNUSED( vsh_testAllCombos ); \
	NOTE_UNUSED( vsh ## shader ); \
	pShaderShadow->SetVertexShader( "gmx_" #shader, _vshIndex.GetIndex() )
