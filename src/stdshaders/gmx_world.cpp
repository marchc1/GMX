#include "BaseVSShader.h"
#include "convar.h"
#include "lightmappedgeneric_dx9_helper.h"
#include "gmx_sun.h"
#include "gmx/client/sun_shadows.h"
#include "gmx/client/world_shader.h"
#include "tier1/keyvalues.h"

#include "world4way_vs30.inc"
#include "world4way_ps30.inc"

// GMX's world shader: what LightmappedGeneric, WorldVertexTransition and Lightmapped_4WayBlend draw, with the sun drawn
// over lightmaps that leave it out. GMX draws BSP-inserts with copies of their materials on it

static LightmappedGeneric_DX9_Vars_t s_info;

static const bool s_bRegistered = [] {
	gmx::client::WorldKeyValues keyValues;
	keyValues.make = []() -> void * { return new KeyValues( "GMX_World" ); };
	keyValues.set = []( void *pKeyValues, const char *pKey, const char *pValue ) {
		static_cast<KeyValues *>( pKeyValues )->SetString( pKey, pValue );
	};
	gmx::client::SetWorldKeyValues( keyValues );
	return true;
}();

BEGIN_VS_SHADER( GMX_World, "GMX's world shader" )

	BEGIN_SHADER_PARAMS
		SHADER_PARAM( ALBEDO, SHADER_PARAM_TYPE_TEXTURE, "shadertest/BaseTexture", "albedo (Base texture with no baked lighting)" )
		SHADER_PARAM( SELFILLUMTINT, SHADER_PARAM_TYPE_COLOR, "[1 1 1]", "Self-illumination tint" )
		SHADER_PARAM( DETAIL, SHADER_PARAM_TYPE_TEXTURE, "shadertest/detail", "detail texture" )
		SHADER_PARAM( DETAILFRAME, SHADER_PARAM_TYPE_INTEGER, "0", "frame number for $detail" )
		SHADER_PARAM( DETAILSCALE, SHADER_PARAM_TYPE_FLOAT, "4", "scale of the detail texture" )
		SHADER_PARAM( ALPHA2, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( DETAILBLENDMODE, SHADER_PARAM_TYPE_INTEGER, "0", "mode for combining detail texture with base. 0=normal, 1= additive, 2=alpha blend detail over base, 3=crossfade" )
		SHADER_PARAM( DETAILBLENDFACTOR, SHADER_PARAM_TYPE_FLOAT, "1", "blend amount for detail texture." )
		SHADER_PARAM( DETAILTINT, SHADER_PARAM_TYPE_COLOR, "[1 1 1]", "detail texture tint" )
		SHADER_PARAM( ENVMAP, SHADER_PARAM_TYPE_TEXTURE, "shadertest/shadertest_env", "envmap" )
		SHADER_PARAM( ENVMAPFRAME, SHADER_PARAM_TYPE_INTEGER, "", "" )
		SHADER_PARAM( ENVMAPMASK, SHADER_PARAM_TYPE_TEXTURE, "shadertest/shadertest_envmask", "envmap mask" )
		SHADER_PARAM( ENVMAPMASKFRAME, SHADER_PARAM_TYPE_INTEGER, "", "" )
		SHADER_PARAM( ENVMAPMASKTRANSFORM, SHADER_PARAM_TYPE_MATRIX, "center .5 .5 scale 1 1 rotate 0 translate 0 0", "$envmapmask texcoord transform" )
		SHADER_PARAM( ENVMAPTINT, SHADER_PARAM_TYPE_COLOR, "[1 1 1]", "envmap tint" )
		SHADER_PARAM( BUMPMAP, SHADER_PARAM_TYPE_TEXTURE, "models/shadertest/shader1_normal", "bump map" )
		SHADER_PARAM( BUMPFRAME, SHADER_PARAM_TYPE_INTEGER, "0", "frame number for $bumpmap" )
		SHADER_PARAM( BUMPTRANSFORM, SHADER_PARAM_TYPE_MATRIX, "center .5 .5 scale 1 1 rotate 0 translate 0 0", "$bumpmap texcoord transform" )
		SHADER_PARAM( ENVMAPCONTRAST, SHADER_PARAM_TYPE_FLOAT, "0.0", "contrast 0 == normal 1 == color*color" )
		SHADER_PARAM( ENVMAPSATURATION, SHADER_PARAM_TYPE_FLOAT, "1.0", "saturation 0 == greyscale 1 == normal" )
		SHADER_PARAM( FRESNELREFLECTION, SHADER_PARAM_TYPE_FLOAT, "1.0", "1.0 == mirror, 0.0 == water" )
		SHADER_PARAM( NODIFFUSEBUMPLIGHTING, SHADER_PARAM_TYPE_INTEGER, "0", "0 == Use diffuse bump lighting, 1 = No diffuse bump lighting" )
		SHADER_PARAM( BUMPMAP2, SHADER_PARAM_TYPE_TEXTURE, "models/shadertest/shader3_normal", "bump map" )
		SHADER_PARAM( BUMPFRAME2, SHADER_PARAM_TYPE_INTEGER, "0", "frame number for $bumpmap" )
		SHADER_PARAM( BUMPTRANSFORM2, SHADER_PARAM_TYPE_MATRIX, "center .5 .5 scale 1 1 rotate 0 translate 0 0", "$bumpmap texcoord transform" )
		SHADER_PARAM( BUMPMASK, SHADER_PARAM_TYPE_TEXTURE, "models/shadertest/shader3_normal", "bump map" )
		SHADER_PARAM( BASETEXTURE2, SHADER_PARAM_TYPE_TEXTURE, "shadertest/lightmappedtexture", "Blended texture" )
		SHADER_PARAM( FRAME2, SHADER_PARAM_TYPE_INTEGER, "0", "frame number for $basetexture2" )
		SHADER_PARAM( BASETEXTURENOENVMAP, SHADER_PARAM_TYPE_BOOL, "0", "" )
		SHADER_PARAM( BASETEXTURE2NOENVMAP, SHADER_PARAM_TYPE_BOOL, "0", "" )
		SHADER_PARAM( DETAIL_ALPHA_MASK_BASE_TEXTURE, SHADER_PARAM_TYPE_BOOL, "0",
			"If this is 1, then when detail alpha=0, no base texture is blended and when "
			"detail alpha=1, you get detail*base*lightmap" )
		SHADER_PARAM( LIGHTWARPTEXTURE, SHADER_PARAM_TYPE_TEXTURE, "", "light munging lookup texture" )
		SHADER_PARAM( BLENDMODULATETEXTURE, SHADER_PARAM_TYPE_TEXTURE, "", "texture to use r/g channels for blend range for" )
		SHADER_PARAM( MASKEDBLENDING, SHADER_PARAM_TYPE_INTEGER, "0", "blend using texture with no vertex alpha. For using texture blending on non-displacements" )
		SHADER_PARAM( BLENDMASKTRANSFORM, SHADER_PARAM_TYPE_MATRIX, "center .5 .5 scale 1 1 rotate 0 translate 0 0", "$blendmodulatetexture texcoord transform" )
		SHADER_PARAM( SSBUMP, SHADER_PARAM_TYPE_INTEGER, "0", "whether or not to use alternate bumpmap format with height" )
		SHADER_PARAM( SEAMLESS_SCALE, SHADER_PARAM_TYPE_FLOAT, "0", "Scale factor for 'seamless' texture mapping. 0 means to use ordinary mapping" )
		SHADER_PARAM( ALPHATESTREFERENCE, SHADER_PARAM_TYPE_FLOAT, "0.0", "" )
		SHADER_PARAM( SOFTEDGES, SHADER_PARAM_TYPE_BOOL, "0", "Enable soft edges to distance coded textures." )
		SHADER_PARAM( EDGESOFTNESSSTART, SHADER_PARAM_TYPE_FLOAT, "0.6", "Start value for soft edges for distancealpha." )
		SHADER_PARAM( EDGESOFTNESSEND, SHADER_PARAM_TYPE_FLOAT, "0.5", "End value for soft edges for distancealpha." )
		SHADER_PARAM( OUTLINE, SHADER_PARAM_TYPE_BOOL, "0", "Enable outline for distance coded textures." )
		SHADER_PARAM( OUTLINECOLOR, SHADER_PARAM_TYPE_COLOR, "[1 1 1]", "color of outline for distance coded images." )
		SHADER_PARAM( OUTLINEALPHA, SHADER_PARAM_TYPE_FLOAT, "0.0", "alpha value for outline" )
		SHADER_PARAM( OUTLINESTART0, SHADER_PARAM_TYPE_FLOAT, "0.0", "outer start value for outline" )
		SHADER_PARAM( OUTLINESTART1, SHADER_PARAM_TYPE_FLOAT, "0.0", "inner start value for outline" )
		SHADER_PARAM( OUTLINEEND0, SHADER_PARAM_TYPE_FLOAT, "0.0", "inner end value for outline" )
		SHADER_PARAM( OUTLINEEND1, SHADER_PARAM_TYPE_FLOAT, "0.0", "outer end value for outline" )
		SHADER_PARAM( PHONG, SHADER_PARAM_TYPE_BOOL, "1", "Phong" )
		SHADER_PARAM( PHONGEXPONENT, SHADER_PARAM_TYPE_FLOAT, "5.0", "Phong exponent for Key (CSM Casting) Light - on $basetexture" )
		SHADER_PARAM( PHONGEXPONENT2, SHADER_PARAM_TYPE_FLOAT, "5.0", "Phong exponent for Key (CSM Casting) Light - on $basetexture2" )
		SHADER_PARAM( PHONGBASETINT, SHADER_PARAM_TYPE_FLOAT, "0.0", "Amount to tint Phong * $basetexture" )
		SHADER_PARAM( PHONGBASETINT2, SHADER_PARAM_TYPE_FLOAT, "0.0", "Amount to tint Phong * $basetexture2" )
		SHADER_PARAM( PHONGMASKCONTRASTBRIGHTNESS, SHADER_PARAM_TYPE_VEC2, "[1.0 0.0]", "Contrast and Brightness for Phong Mask generation using $basetexture" )
		SHADER_PARAM( PHONGMASKCONTRASTBRIGHTNESS2, SHADER_PARAM_TYPE_VEC2, "[1.0 0.0]", "Contrast and Brightness for Phong Mask generation using $basetexture2" )
		SHADER_PARAM( PHONGAMOUNT, SHADER_PARAM_TYPE_VEC4, "[1.0 1.0 1.0 1.0]", "Phong tint and amount on $basetexture" )
		SHADER_PARAM( PHONGAMOUNT2, SHADER_PARAM_TYPE_VEC4, "[1.0 1.0 1.0 1.0]", "Phong tint and amount on $basetexture2" )
		SHADER_PARAM( ADDBUMPMAPS, SHADER_PARAM_TYPE_BOOL, "0", "Add bump map 1 and 2 together, renormalize" )
		SHADER_PARAM( ENVMAPLIGHTSCALE, SHADER_PARAM_TYPE_FLOAT, "0.0", "How much the lightmap effects environment map reflection" )
		SHADER_PARAM( ENVMAPLIGHTSCALEMINMAX, SHADER_PARAM_TYPE_VEC2, "[0.0 1.0]", "Thresholds for the lightmap envmap effect" )
		SHADER_PARAM( POINTSAMPLEMAGFILTER, SHADER_PARAM_TYPE_BOOL, "0", "Point sample texture mag filter" )

		// Lightmapped_4WayBlend's
		SHADER_PARAM( BASETEXTURE3, SHADER_PARAM_TYPE_TEXTURE, "", "third texture, over the first two" )
		SHADER_PARAM( FRAME3, SHADER_PARAM_TYPE_INTEGER, "0", "frame number for $basetexture3" )
		SHADER_PARAM( BASETEXTURE4, SHADER_PARAM_TYPE_TEXTURE, "", "fourth texture, over the rest" )
		SHADER_PARAM( FRAME4, SHADER_PARAM_TYPE_INTEGER, "0", "frame number for $basetexture4" )
		SHADER_PARAM( TEXTURE1_LUMSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE1_LUMEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE2_LUMSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE2_LUMEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE3_LUMSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE3_LUMEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE4_LUMSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE4_LUMEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( LUMBLENDFACTOR2, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( LUMBLENDFACTOR3, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( LUMBLENDFACTOR4, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE2_BLENDSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE2_BLENDEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE3_BLENDSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE3_BLENDEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE4_BLENDSTART, SHADER_PARAM_TYPE_FLOAT, "0", "" )
		SHADER_PARAM( TEXTURE4_BLENDEND, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( TEXTURE2_UVSCALE, SHADER_PARAM_TYPE_VEC2, "[1 1]", "" )
		SHADER_PARAM( TEXTURE3_UVSCALE, SHADER_PARAM_TYPE_VEC2, "[1 1]", "" )
		SHADER_PARAM( TEXTURE4_UVSCALE, SHADER_PARAM_TYPE_VEC2, "[1 1]", "" )
		SHADER_PARAM( DETAILBLENDFACTOR2, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( DETAILBLENDFACTOR3, SHADER_PARAM_TYPE_FLOAT, "1", "" )
		SHADER_PARAM( DETAILBLENDFACTOR4, SHADER_PARAM_TYPE_FLOAT, "1", "" )
	END_SHADER_PARAMS

	void SetupVars( LightmappedGeneric_DX9_Vars_t &info )
	{
		info.m_nBaseTexture = BASETEXTURE;
		info.m_nBaseTextureFrame = FRAME;
		info.m_nBaseTextureTransform = BASETEXTURETRANSFORM;
		info.m_nAlbedo = ALBEDO;
		info.m_nSelfIllumTint = SELFILLUMTINT;
		info.m_nAlpha2 = ALPHA2;
		info.m_nDetail = DETAIL;
		info.m_nDetailFrame = DETAILFRAME;
		info.m_nDetailScale = DETAILSCALE;
		info.m_nDetailTextureCombineMode = DETAILBLENDMODE;
		info.m_nDetailTextureBlendFactor = DETAILBLENDFACTOR;
		info.m_nDetailTint = DETAILTINT;
		info.m_nEnvmap = ENVMAP;
		info.m_nEnvmapFrame = ENVMAPFRAME;
		info.m_nEnvmapMask = ENVMAPMASK;
		info.m_nEnvmapMaskFrame = ENVMAPMASKFRAME;
		info.m_nEnvmapMaskTransform = ENVMAPMASKTRANSFORM;
		info.m_nEnvmapTint = ENVMAPTINT;
		info.m_nBumpmap = BUMPMAP;
		info.m_nBumpFrame = BUMPFRAME;
		info.m_nBumpTransform = BUMPTRANSFORM;
		info.m_nEnvmapContrast = ENVMAPCONTRAST;
		info.m_nEnvmapSaturation = ENVMAPSATURATION;
		info.m_nFresnelReflection = FRESNELREFLECTION;
		info.m_nNoDiffuseBumpLighting = NODIFFUSEBUMPLIGHTING;
		info.m_nBumpmap2 = BUMPMAP2;
		info.m_nBumpFrame2 = BUMPFRAME2;
		info.m_nBumpTransform2 = BUMPTRANSFORM2;
		info.m_nBumpMask = BUMPMASK;
		info.m_nBaseTexture2 = BASETEXTURE2;
		info.m_nBaseTexture2Frame = FRAME2;
		info.m_nBaseTextureNoEnvmap = BASETEXTURENOENVMAP;
		info.m_nBaseTexture2NoEnvmap = BASETEXTURE2NOENVMAP;
		info.m_nDetailAlphaMaskBaseTexture = DETAIL_ALPHA_MASK_BASE_TEXTURE;
		info.m_nFlashlightTexture = FLASHLIGHTTEXTURE;
		info.m_nFlashlightTextureFrame = FLASHLIGHTTEXTUREFRAME;
		info.m_nLightWarpTexture = LIGHTWARPTEXTURE;
		info.m_nBlendModulateTexture = BLENDMODULATETEXTURE;
		info.m_nMaskedBlending = MASKEDBLENDING;
		info.m_nBlendMaskTransform = BLENDMASKTRANSFORM;
		info.m_nSelfShadowedBumpFlag = SSBUMP;
		info.m_nSeamlessMappingScale = SEAMLESS_SCALE;
		info.m_nAlphaTestReference = ALPHATESTREFERENCE;
		info.m_nSoftEdges = SOFTEDGES;
		info.m_nEdgeSoftnessStart = EDGESOFTNESSSTART;
		info.m_nEdgeSoftnessEnd = EDGESOFTNESSEND;
		info.m_nOutline = OUTLINE;
		info.m_nOutlineColor = OUTLINECOLOR;
		info.m_nOutlineAlpha = OUTLINEALPHA;
		info.m_nOutlineStart0 = OUTLINESTART0;
		info.m_nOutlineStart1 = OUTLINESTART1;
		info.m_nOutlineEnd0 = OUTLINEEND0;
		info.m_nOutlineEnd1 = OUTLINEEND1;
		info.m_nEnvmapLightScale = ENVMAPLIGHTSCALE;
		info.m_nEnvmapLightScaleMinMax = ENVMAPLIGHTSCALEMINMAX;
		info.m_nAddBumpmaps = ADDBUMPMAPS;
		info.m_nPhong = PHONG;
		info.m_nPhongExponent = PHONGEXPONENT;
		info.m_nPhongExponent2 = PHONGEXPONENT2;
		info.m_nPhongBaseTint = PHONGBASETINT;
		info.m_nPhongBaseTint2 = PHONGBASETINT2;
		info.m_nPhongMaskContrastBrightness = PHONGMASKCONTRASTBRIGHTNESS;
		info.m_nPhongMaskContrastBrightness2 = PHONGMASKCONTRASTBRIGHTNESS2;
		info.m_nPhongAmount = PHONGAMOUNT;
		info.m_nPhongAmount2 = PHONGAMOUNT2;
		info.m_nPointSampleMagFilter = POINTSAMPLEMAGFILTER;
	}

	bool FourWay( IMaterialVar **params ) const
	{
		return params[BASETEXTURE3]->IsDefined() || params[BASETEXTURE4]->IsDefined();
	}

	// a float or a vector's first two
	void Vec2Of( IMaterialVar *var, float *out ) const
	{
		if ( var->GetType() == MATERIAL_VAR_TYPE_VECTOR )
		{
			var->GetVecValue( out, 2 );
			return;
		}
		out[0] = out[1] = var->GetFloatValue();
	}

	SHADER_FALLBACK
	{
		if ( !g_pHardwareConfig->SupportsShaderModel_3_0() )
			return FourWay( params ) ? "Lightmapped_4WayBlend" : "LightmappedGeneric";
		return 0;
	}

	SHADER_INIT_PARAMS()
	{
		if ( !FourWay( params ) )
		{
			SetupVars( s_info );
			InitParamsLightmappedGeneric_DX9( this, params, pMaterialName, s_info );
			return;
		}
		SET_FLAGS2( MATERIAL_VAR2_LIGHTING_LIGHTMAP );
		const int floats[][2] = { { TEXTURE1_LUMSTART, 0 }, { TEXTURE1_LUMEND, 1 }, { TEXTURE2_LUMSTART, 0 }, { TEXTURE2_LUMEND, 1 },
			{ TEXTURE3_LUMSTART, 0 }, { TEXTURE3_LUMEND, 1 }, { TEXTURE4_LUMSTART, 0 }, { TEXTURE4_LUMEND, 1 }, { LUMBLENDFACTOR2, 1 },
			{ LUMBLENDFACTOR3, 1 }, { LUMBLENDFACTOR4, 1 }, { TEXTURE2_BLENDSTART, 0 }, { TEXTURE2_BLENDEND, 1 }, { TEXTURE3_BLENDSTART, 0 },
			{ TEXTURE3_BLENDEND, 1 }, { TEXTURE4_BLENDSTART, 0 }, { TEXTURE4_BLENDEND, 1 }, { DETAILBLENDFACTOR, 1 }, { DETAILBLENDFACTOR2, 1 },
			{ DETAILBLENDFACTOR3, 1 }, { DETAILBLENDFACTOR4, 1 }, { DETAILSCALE, 4 } };
		for ( const auto &f : floats )
		{
			if ( !params[f[0]]->IsDefined() )
				params[f[0]]->SetFloatValue( (float)f[1] );
		}
		const int uvScales[] = { TEXTURE2_UVSCALE, TEXTURE3_UVSCALE, TEXTURE4_UVSCALE };
		for ( int uvScale : uvScales )
		{
			if ( !params[uvScale]->IsDefined() )
				params[uvScale]->SetVecValue( 1.0f, 1.0f );
		}
		if ( !params[DETAILTINT]->IsDefined() )
			params[DETAILTINT]->SetVecValue( 1.0f, 1.0f, 1.0f );
	}

	SHADER_INIT
	{
		if ( !FourWay( params ) )
		{
			SetupVars( s_info );
			InitLightmappedGeneric_DX9( this, params, s_info );
			return;
		}
		const int textures[] = { BASETEXTURE, BASETEXTURE2, BASETEXTURE3, BASETEXTURE4 };
		for ( int texture : textures )
		{
			if ( params[texture]->IsDefined() )
				LoadTexture( texture, TEXTUREFLAGS_SRGB );
		}
		if ( params[DETAIL]->IsDefined() )
			LoadTexture( DETAIL );
	}

	SHADER_DRAW
	{
		if ( !FourWay( params ) )
		{
			DrawLightmappedGeneric_DX9( this, params, pShaderAPI, pShaderShadow, s_info, pContextDataPtr );
			return;
		}

		// no flashlight on the four-way blend
		if ( UsingFlashlight( params ) )
		{
			Draw( false );
			return;
		}

		bool bDetail = params[DETAIL]->IsTexture();
		bool bOpaque = !IS_FLAG_SET( MATERIAL_VAR_TRANSLUCENT );
		SHADOW_STATE
		{
			pShaderShadow->EnableTexture( SHADER_SAMPLER0, true );
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER0, true );
			pShaderShadow->EnableTexture( SHADER_SAMPLER1, true );
			pShaderShadow->EnableSRGBRead( SHADER_SAMPLER1, g_pHardwareConfig->GetHDRType() == HDR_TYPE_NONE );
			const Sampler_t samplers[] = { SHADER_SAMPLER7, SHADER_SAMPLER8, SHADER_SAMPLER11 };
			for ( Sampler_t sampler : samplers )
			{
				pShaderShadow->EnableTexture( sampler, true );
				pShaderShadow->EnableSRGBRead( sampler, true );
			}
			if ( bDetail )
			{
				pShaderShadow->EnableTexture( SHADER_SAMPLER12, true );
				pShaderShadow->EnableSRGBRead( SHADER_SAMPLER12, false );
			}
			GmxSunShadowState( pShaderShadow );

			pShaderShadow->VertexShaderVertexFormat( VERTEX_POSITION | VERTEX_NORMAL | VERTEX_SPECULAR, 2, NULL, 0 );

			DECLARE_STATIC_VERTEX_SHADER( world4way_vs30 );
			SET_STATIC_VERTEX_SHADER( world4way_vs30 );
			DECLARE_STATIC_PIXEL_SHADER( world4way_ps30 );
			SET_STATIC_PIXEL_SHADER_COMBO( DETAILTEXTURE, bDetail );
			SET_STATIC_PIXEL_SHADER( world4way_ps30 );

			if ( IS_FLAG_SET( MATERIAL_VAR_TRANSLUCENT ) )
				EnableAlphaBlending( SHADER_BLEND_SRC_ALPHA, SHADER_BLEND_ONE_MINUS_SRC_ALPHA );
			pShaderShadow->EnableAlphaWrites( bOpaque );
			pShaderShadow->EnableSRGBWrite( true );
			DefaultFog();
		}
		DYNAMIC_STATE
		{
			BindTexture( SHADER_SAMPLER0, BASETEXTURE, FRAME );
			pShaderAPI->BindStandardTexture( SHADER_SAMPLER1, TEXTURE_LIGHTMAP );
			const int textures[][3] = { { SHADER_SAMPLER7, BASETEXTURE2, FRAME2 }, { SHADER_SAMPLER8, BASETEXTURE3, FRAME3 },
				{ SHADER_SAMPLER11, BASETEXTURE4, FRAME4 } };
			for ( const auto &t : textures )
			{
				if ( params[t[1]]->IsTexture() )
					BindTexture( (Sampler_t)t[0], t[1], t[2] );
				else
					pShaderAPI->BindStandardTexture( (Sampler_t)t[0], TEXTURE_GREY );
			}
			if ( bDetail )
				BindTexture( SHADER_SAMPLER12, DETAIL, DETAILFRAME );

			SetVertexShaderTextureTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_0, BASETEXTURETRANSFORM );
			SetVertexShaderTextureScaledTransform( VERTEX_SHADER_SHADER_SPECIFIC_CONST_2, BASETEXTURETRANSFORM, DETAILSCALE );

			float flLightmapScale = pShaderAPI->GetLightMapScaleFactor();
			float lum12[4] = { params[TEXTURE1_LUMSTART]->GetFloatValue(), params[TEXTURE1_LUMEND]->GetFloatValue(),
				params[TEXTURE2_LUMSTART]->GetFloatValue(), params[TEXTURE2_LUMEND]->GetFloatValue() };
			float lum34[4] = { params[TEXTURE3_LUMSTART]->GetFloatValue(), params[TEXTURE3_LUMEND]->GetFloatValue(),
				params[TEXTURE4_LUMSTART]->GetFloatValue(), params[TEXTURE4_LUMEND]->GetFloatValue() };
			float detailTint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			params[DETAILTINT]->GetVecValue( detailTint, 3 );
			float detailFactors[4] = { params[DETAILBLENDFACTOR]->GetFloatValue(), params[DETAILBLENDFACTOR2]->GetFloatValue(),
				params[DETAILBLENDFACTOR3]->GetFloatValue(), params[DETAILBLENDFACTOR4]->GetFloatValue() };
			float tint[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			params[COLOR]->GetVecValue( tint, 3 );
			for ( int i = 0; i < 3; i++ )
				tint[i] *= flLightmapScale;
			tint[3] = GetAlpha( params );
			float blend23[4] = { params[TEXTURE2_BLENDSTART]->GetFloatValue(), params[TEXTURE2_BLENDEND]->GetFloatValue(),
				params[TEXTURE3_BLENDSTART]->GetFloatValue(), params[TEXTURE3_BLENDEND]->GetFloatValue() };
			float uvScales23[4];
			Vec2Of( params[TEXTURE2_UVSCALE], uvScales23 );
			Vec2Of( params[TEXTURE3_UVSCALE], uvScales23 + 2 );
			float blend4[4] = { params[TEXTURE4_BLENDSTART]->GetFloatValue(), params[TEXTURE4_BLENDEND]->GetFloatValue(), 1.0f, 1.0f };
			Vec2Of( params[TEXTURE4_UVSCALE], blend4 + 2 );
			float lumBlends[4] = { params[LUMBLENDFACTOR2]->GetFloatValue(), params[LUMBLENDFACTOR3]->GetFloatValue(),
				params[LUMBLENDFACTOR4]->GetFloatValue(), 0.0f };
			float eye[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			pShaderAPI->GetWorldSpaceCameraPosition( eye );

			pShaderAPI->SetPixelShaderConstant( 5, lum12 );
			pShaderAPI->SetPixelShaderConstant( 6, lum34 );
			pShaderAPI->SetPixelShaderConstant( 8, detailTint );
			pShaderAPI->SetPixelShaderConstant( 9, detailFactors );
			pShaderAPI->SetPixelShaderConstant( 10, eye );
			pShaderAPI->SetPixelShaderFogParams( 11 );
			pShaderAPI->SetPixelShaderConstant( 12, tint );
			pShaderAPI->SetPixelShaderConstant( 15, blend23 );
			pShaderAPI->SetPixelShaderConstant( 16, uvScales23 );
			pShaderAPI->SetPixelShaderConstant( 17, blend4 );
			pShaderAPI->SetPixelShaderConstant( 18, lumBlends );

			DECLARE_DYNAMIC_VERTEX_SHADER( world4way_vs30 );
			SET_DYNAMIC_VERTEX_SHADER( world4way_vs30 );
			DECLARE_DYNAMIC_PIXEL_SHADER( world4way_ps30 );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( PIXELFOGTYPE, pShaderAPI->GetPixelFogCombo() );
			SET_DYNAMIC_PIXEL_SHADER_COMBO( WRITE_DEPTH_TO_DESTALPHA, bOpaque && pShaderAPI->ShouldWriteDepthToDestAlpha() );
			SET_DYNAMIC_PIXEL_SHADER( world4way_ps30 );

			GmxSunDynamicState( this, pShaderAPI, pShaderAPI->GetIntRenderingParameter( gmx::client::SunApartParameter ) != 0,
				1.0f / flLightmapScale );
		}
		Draw();
	}
END_SHADER
