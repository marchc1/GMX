// The world's sun over lightmaps that leave it out, shadowed from GMX's cascade atlas. The constants are laid out in
// client/sun_shadows.h

const float4 g_GmxSunAxes[3]		: register( c40 );
const float4 g_GmxSunCascades[4]	: register( c43 );
const float4 g_GmxSunDepths[4]		: register( c47 );
const float4 g_GmxSunColour			: register( c51 );
const float4 g_GmxToSun				: register( c52 );
const float4 g_GmxSunDebug			: register( c53 );

sampler GmxSunAtlasSampler			: register( s15 );

// how far along its normal a point is pushed before it's looked up, in its cascade's texels
#define GMX_SUN_NORMAL_OFFSET	1.5
// and how much nearer the sun its depth is taken
#define GMX_SUN_DEPTH_BIAS		1.0

// How much of the sun reaches a point in the frame, 0 to 1. normal is its surface's. cascadeOut is the cascade it's in, -1
// for none
float GmxSunShadow( float3 worldPos, float3 normal, out float cascadeOut )
{
	float3 light = float3( dot( worldPos, g_GmxSunAxes[0].xyz ), dot( worldPos, g_GmxSunAxes[1].xyz ), dot( worldPos, g_GmxSunAxes[2].xyz ) )
		+ float3( g_GmxSunAxes[0].w, g_GmxSunAxes[1].w, g_GmxSunAxes[2].w );
	float3 lightNormal = float3( dot( normal, g_GmxSunAxes[0].xyz ), dot( normal, g_GmxSunAxes[1].xyz ), dot( normal, g_GmxSunAxes[2].xyz ) );

	// the finest cascade it's well inside
	float found = 0.0f;
	cascadeOut = -1.0f;
	float4 cascade = float4( 0.0f, 0.0f, 0.0f, 0.0f );
	float4 depths = float4( 0.0f, 0.0f, 0.0f, 0.0f );
	float2 corner = float2( 0.0f, 0.0f );
	[unroll] for ( int i = 3; i >= 0; i-- )
	{
		float2 inside = abs( ( light.xy - g_GmxSunCascades[i].xy ) * g_GmxSunCascades[i].z );
		if ( max( inside.x, inside.y ) < 0.48f )
		{
			found = 1.0f;
			cascadeOut = i;
			cascade = g_GmxSunCascades[i];
			depths = g_GmxSunDepths[i];
			corner = float2( i % 2, i / 2 ) * 0.5f;
		}
	}

	float texel = cascade.w;
	float3 at = light + lightNormal * ( texel * GMX_SUN_NORMAL_OFFSET );
	float2 uv = ( at.xy - cascade.xy ) * cascade.z;
	float depth = ( at.z - depths.x - texel * GMX_SUN_DEPTH_BIAS ) * depths.y;
	// outside every cascade it's lit: a depth nearer than any passes the compare
	depth = found > 0.0f ? depth : -1.0f;

	// D3D9 draws a texel's depth half a texel up and left of where it's sampled
	float step = g_GmxToSun.w;
	float2 atlas = float2( uv.x + 0.5f, 0.5f - uv.y ) * 0.5f + corner + 0.5f * step;

	// four compared bilinear taps, a tent over three by three texels
	float lit = tex2Dlod( GmxSunAtlasSampler, float4( atlas + float2( -0.5f, -0.5f ) * step, depth, 0.0f ) ).x;
	lit += tex2Dlod( GmxSunAtlasSampler, float4( atlas + float2( 0.5f, -0.5f ) * step, depth, 0.0f ) ).x;
	lit += tex2Dlod( GmxSunAtlasSampler, float4( atlas + float2( -0.5f, 0.5f ) * step, depth, 0.0f ) ).x;
	lit += tex2Dlod( GmxSunAtlasSampler, float4( atlas + float2( 0.5f, 0.5f ) * step, depth, 0.0f ) ).x;
	return lit * 0.25f;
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
	float cascade;
	return g_GmxSunColour.rgb * ( nDotL * GmxSunShadow( worldPos, surface, cascade ) );
}

// How lit a surface is, tinted by its cascade: red, green, blue, yellow, grey past them
float3 GmxSunDebug( float3 worldPos, float3x3 tangentSpaceTranspose )
{
	float3 surface = normalize( tangentSpaceTranspose[2] );
	float cascade;
	float lit = GmxSunShadow( worldPos, surface, cascade ) * saturate( dot( surface, g_GmxToSun.xyz ) * 4.0f );
	float3 tint = cascade < 0.0f ? float3( 0.5f, 0.5f, 0.5f ) : cascade < 0.5f ? float3( 1.0f, 0.3f, 0.3f ) : cascade < 1.5f ? float3( 0.3f, 1.0f, 0.3f ) :
		cascade < 2.5f ? float3( 0.3f, 0.3f, 1.0f ) : float3( 1.0f, 1.0f, 0.3f );
	return tint * ( 0.15f + 0.85f * lit );
}
