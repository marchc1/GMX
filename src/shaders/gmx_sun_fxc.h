// The world's sun over lightmaps that leave it out, shadowed from GMX's tile atlas. The constants are laid out in
// client/sun_shadows.h, the tiles in client/sun_tiles.h

const float4 g_GmxSunAxes[3]		: register( c40 );
const float4 g_GmxSunLevels[4]		: register( c43 );
const float4 g_GmxSunHave[4]		: register( c47 );
const float4 g_GmxSunColour			: register( c51 );
const float4 g_GmxToSun				: register( c52 );
const float4 g_GmxSunDebug			: register( c53 );

sampler GmxSunAtlasSampler			: register( s15 );

// a level's window is this many tiles on a side, and its part of the atlas this many texels
#define GMX_SUN_TILES			6.0
#define GMX_SUN_LEVEL_TEXELS	3072.0
// how far along its normal a point is pushed before it's looked up, in its level's texels
#define GMX_SUN_NORMAL_OFFSET	1.5
// and how far up its depth is taken
#define GMX_SUN_DEPTH_BIAS		1.5
// a level fades into the next between these many tiles in from its window's edge
#define GMX_SUN_FADE_INNER		0.6
#define GMX_SUN_FADE_OUTER		0.1

float3 GmxSunLightSpace( float3 worldPos )
{
	return float3( dot( worldPos, g_GmxSunAxes[0].xyz ), dot( worldPos, g_GmxSunAxes[1].xyz ), dot( worldPos, g_GmxSunAxes[2].xyz ) )
		+ float3( g_GmxSunAxes[0].w, g_GmxSunAxes[1].w, g_GmxSunAxes[2].w );
}

// How much of the sun reaches a point by one level's tiles, 0 to 1
float GmxSunLevelShadow( float level, float3 worldPos, float3 normal )
{
	float4 tiles = g_GmxSunLevels[level];
	float3 light = GmxSunLightSpace( worldPos + normal * ( tiles.w * GMX_SUN_NORMAL_OFFSET ) );
	float depth = light.z + tiles.w * GMX_SUN_DEPTH_BIAS * g_GmxSunAxes[2].z;

	// the tiles sit in the level's part of the atlas by x and y modulo the window, rows running down as y runs up
	float2 period = frac( light.xy * ( tiles.z / GMX_SUN_TILES ) );
	float2 texel = float2( period.x, 1.0f - period.y ) * GMX_SUN_LEVEL_TEXELS;
	float2 corner = float2( fmod( level, 2.0f ), floor( level / 2.0f ) ) * GMX_SUN_LEVEL_TEXELS;
	float step = g_GmxToSun.w;

	// four compared bilinear taps, a tent over three by three texels. D3D9 draws a texel's depth half a texel up and
	// left of where it's sampled
	float lit = 0.0f;
	const float2 taps[4] = { float2( -0.5f, -0.5f ), float2( 0.5f, -0.5f ), float2( -0.5f, 0.5f ), float2( 0.5f, 0.5f ) };
	[unroll] for ( int i = 0; i < 4; i++ )
	{
		float2 at = texel + taps[i];
		at -= floor( at / GMX_SUN_LEVEL_TEXELS ) * GMX_SUN_LEVEL_TEXELS;
		at = clamp( at, 0.5f, GMX_SUN_LEVEL_TEXELS - 0.5f );
		lit += tex2Dlod( GmxSunAtlasSampler, float4( ( corner + at + 0.5f ) * step, depth, 0.0f ) ).x;
	}
	return lit * 0.25f;
}

// How much of the sun reaches a point in the frame, 0 to 1. normal is its surface's. levelOut is the finest level it's
// in, -1 for none
float GmxSunShadow( float3 worldPos, float3 normal, out float levelOut )
{
	float3 light = GmxSunLightSpace( worldPos );
	float lit = 0.0f;
	float left = 1.0f;
	levelOut = -1.0f;
	[unroll] for ( int i = 0; i < 4; i++ )
	{
		float2 into = ( light.xy - g_GmxSunLevels[i].xy ) * g_GmxSunLevels[i].z;
		float edge = min( min( into.x, GMX_SUN_TILES - into.x ), min( into.y, GMX_SUN_TILES - into.y ) );
		float weight = saturate( ( edge - GMX_SUN_FADE_OUTER ) / ( GMX_SUN_FADE_INNER - GMX_SUN_FADE_OUTER ) ) * g_GmxSunHave[i].x * left;
		if ( weight > 0.0f )
		{
			levelOut = levelOut < 0.0f ? i : levelOut;
			lit += weight * GmxSunLevelShadow( i, worldPos, normal );
			left -= weight;
		}
	}
	// past every level it's lit
	return lit + left;
}

// The sun's light on a surface, before its albedo: tangentSpaceTranspose's rows are its tangents and its normal, normal is
// in tangent space
float3 GmxSunLight( float3 worldPos, float3x3 tangentSpaceTranspose, float3 normal )
{
	float3 surface = normalize( tangentSpaceTranspose[2] );
	float3 bumped = normalize( mul( normal, tangentSpaceTranspose ) );
	float nDotL = saturate( dot( bumped, g_GmxToSun.xyz ) );
	// faces turned from the sun are in their own shadow, whatever their bumps say
	nDotL *= saturate( dot( surface, g_GmxToSun.xyz ) * 4.0f );
	if ( nDotL <= 0.0f )
		return float3( 0.0f, 0.0f, 0.0f );
	float level;
	return g_GmxSunColour.rgb * ( nDotL * GmxSunShadow( worldPos, surface, level ) );
}

// How lit a surface is, tinted by its finest level: red, green, blue, yellow, grey past them
float3 GmxSunDebug( float3 worldPos, float3x3 tangentSpaceTranspose )
{
	float3 surface = normalize( tangentSpaceTranspose[2] );
	float level;
	float lit = GmxSunShadow( worldPos, surface, level ) * saturate( dot( surface, g_GmxToSun.xyz ) * 4.0f );
	float3 tint = level < 0.0f ? float3( 0.5f, 0.5f, 0.5f ) : level < 0.5f ? float3( 1.0f, 0.3f, 0.3f ) : level < 1.5f ? float3( 0.3f, 1.0f, 0.3f ) :
		level < 2.5f ? float3( 0.3f, 0.3f, 1.0f ) : float3( 1.0f, 1.0f, 0.3f );
	return tint * ( 0.15f + 0.85f * lit );
}
