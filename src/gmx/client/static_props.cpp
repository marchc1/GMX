#include "gmx/client/static_props.h"

#include "gmx/client/bsp_insert_renderer.h"
#include "gmx/client/game_files.h"
#include "gmx/client/render_space.h"
#include "gmx/client/render_thread.h"
#include "gmx/client/sun_shadows.h"
#include "gmx/engine/double_queries.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"
#include "gmx/shaders/embedded_sources.h"
#include "gmx/world/bsp_insert_mesh.h"
#include "gmx/world/generator.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"
#include "gmx/world/studio_model.h"
#include "gmx/world/vmt.h"
#include "gmx/world/vtf.h"

#include "gmxbsplib.h"

#include <windows.h>
#include <d3d9.h>
#include <d3dcommon.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

namespace gmx::client
{
	namespace
	{
		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}

		// GPU objects outlive the main thread's hold on them: they're let go on the render thread
		std::mutex retiredMutex;
		std::vector<IUnknown*> retired;

		void Retire(IUnknown* object)
		{
			if (!object)
				return;
			std::scoped_lock lock(retiredMutex);
			retired.push_back(object);
		}

		struct Texture
		{
			world::Texture image;
			/// Render thread
			IDirect3DTexture9* gpu = nullptr;
			bool failed = false;

			~Texture() { Retire(gpu); }
		};

		struct Material
		{
			std::shared_ptr<Texture> base;
			std::shared_ptr<Texture> detail;
			float detailScale = 4.0f;
			float detailBlend = 1.0f;
			std::array<float, 3> color{1.0f, 1.0f, 1.0f};
			bool alphaTest = false;
			float alphaReference = 0.7f;
			bool noCull = false;
			bool unlit = false;
			/// $bumpmap: lit a pixel at a time, as a bumped VertexLitGeneric is
			std::shared_ptr<Texture> bump;
			bool halfLambert = false;
			bool selfIllum = false;
			std::array<float, 3> selfIllumTint{1.0f, 1.0f, 1.0f};
			/// $selfillummask, instead of the base's alpha
			std::shared_ptr<Texture> selfIllumMask;
			/// $phong: highlights from the sun and the lamps, a pixel at a time, as a phong VertexLitGeneric has them
			bool phong = false;
			/// $phongexponent, or negative for $phongexponenttexture's
			float phongExponent = 5.0f;
			float phongBoost = 1.0f;
			std::array<float, 3> phongFresnel{0.0f, 0.5f, 1.0f};
			std::array<float, 3> phongTint{1.0f, 1.0f, 1.0f};
			/// $basemapalphaphongmask, instead of the bump map's alpha
			bool phongBaseMask = false;
			/// $phongalbedotint, by the exponent texture's green
			bool phongAlbedoTint = false;
			std::shared_ptr<Texture> phongExponentTexture;
		};

		struct GpuMesh
		{
			IDirect3DVertexBuffer9* vertices = nullptr;
			IDirect3DIndexBuffer9* indices = nullptr;
		};

		struct Model
		{
			/// Each level of detail drawn, from LOD 0. The first has the bounds, switch points and root LOD
			std::vector<world::StudioModel> lods;
			/// By LOD 0's materials, null for one not drawn
			std::vector<std::shared_ptr<Material>> materials;
			/// Render thread, by LOD, a mesh each
			std::vector<std::vector<GpuMesh>> gpu;
			bool gpuMade = false;

			~Model()
			{
				for (auto& lod : gpu)
				{
					for (auto& mesh : lod)
					{
						Retire(mesh.vertices);
						Retire(mesh.indices);
					}
				}
			}
		};

		/// A prop's place in the insert and the light it's in: 3 rows of a 3x4 matrix, then the light from +x, -x, +y,
		/// -y, +z and -z, then how faded in it is in the view, 1 solid, then its local lights as the shader finds them in
		/// the batch's table: from 1, 0 the sun, -1 none
		struct Instance
		{
			float rows[3][4];
			float cube[6][3];
			float fade = 1.0f;
			float lights[world::MaxLocalLights] = {-1.0f, -1.0f, -1.0f, -1.0f};
		};
		static_assert(sizeof(Instance) == 140);

		/// A local light that isn't there
		constexpr int NoLight = -2;

		/// STATIC_PROP_FLAG_FADES's distances squared, as CStaticPropMgr keeps them. A negative maxSq never fades
		struct Fade
		{
			float minSq = 0.0f;
			float maxSq = -1.0f;
			float falloff = 0.0f;
		};

		/// STATIC_PROP_FLAG_FADES
		constexpr std::uint32_t StaticPropFades = 0x1;

		Fade FadeOf(bool fades, float min, float max)
		{
			if (!fades)
				return {};
			Fade fade{min * min, max * max, 255.0f};
			if (fade.maxSq != fade.minSq)
				fade.falloff = 255.0f / (fade.maxSq - fade.minSq);
			return fade;
		}

		/// CStaticPropMgr::ComputePropOpacity's alpha, from 0 to 255
		int AlphaAt(const Fade& fade, float distanceSq)
		{
			if (fade.maxSq < 0.0f)
				return 255;
			if (distanceSq >= fade.maxSq)
				return 0;
			if (distanceSq <= fade.minSq)
				return 255;
			return std::clamp(static_cast<int>(fade.falloff * (fade.maxSq - distanceSq)), 0, 255);
		}

		struct Group
		{
			std::shared_ptr<Model> model;
			int skin = 0;
			std::vector<Instance> instances;
			/// Where each instance's light is looked up, in the insert: the middle of its bounds
			std::vector<math::Vector3d> lightAt;
			/// Each instance's bounds as a sphere: lightAt and a radius
			std::vector<float> radii;
			/// Each instance's highest point, in the insert
			std::vector<double> tops;
			std::vector<Fade> fades;
			/// Each instance's local lights: indices into the props' lights, world::SunLight or NoLight
			std::vector<std::array<int, world::MaxLocalLights>> locals;
		};

		struct Files
		{
			std::map<std::string, std::shared_ptr<Model>, std::less<>> models;
			std::map<std::string, std::shared_ptr<Material>, std::less<>> materials;
			std::map<std::string, std::shared_ptr<Texture>, std::less<>> textures;
			/// Names that didn't load, not tried again
			std::map<std::string, bool, std::less<>> failed;
		};

		Files& FilesNow()
		{
			static Files files;
			return files;
		}

		std::shared_ptr<Texture> LoadTexture(std::string_view name)
		{
			auto& files = FilesNow();
			auto key = Normalized(name);
			if (auto found = files.textures.find(key); found != files.textures.end())
				return found->second;
			if (files.failed.contains(key))
				return nullptr;
			auto bytes = ReadGameFile("materials/" + key + ".vtf");
			auto image = bytes ? world::ParseVtf(*bytes) : std::unexpected(std::string("not found"));
			if (!image)
			{
				Log::Warning("static props: texture {}: {}", key, image.error());
				files.failed[key] = true;
				return nullptr;
			}
			auto texture = std::make_shared<Texture>();
			texture->image = std::move(*image);
			files.textures.emplace(key, texture);
			return texture;
		}

		/// A bump map pointing straight out, alpha 1
		Texture& FlatNormal()
		{
			static Texture flat = [] {
				Texture made;
				made.image.width = 1;
				made.image.height = 1;
				made.image.format = world::TexelFormat::Bgra8;
				made.image.mips = {{255, 128, 128, 255}};
				return made;
			}();
			return flat;
		}

		/// From the first of the folders that has it
		std::shared_ptr<Material> LoadMaterial(const std::string& name, const std::vector<std::string>& folders)
		{
			auto& files = FilesNow();
			for (const auto& folder : folders)
			{
				auto key = Normalized(folder + name);
				if (auto found = files.materials.find(key); found != files.materials.end())
					return found->second;
				auto vmt = LoadVmt("materials/" + key + ".vmt");
				if (!vmt)
					continue;
				auto material = std::make_shared<Material>();
				if (auto base = vmt->Get("$basetexture"))
					material->base = LoadTexture(*base);
				// mod2x is the only blend drawn
				if (auto detail = vmt->Get("$detail"); detail && vmt->Number("$detailblendmode").value_or(0.0) == 0.0)
				{
					material->detail = LoadTexture(*detail);
					material->detailScale = static_cast<float>(vmt->Number("$detailscale").value_or(4.0));
					material->detailBlend = static_cast<float>(vmt->Number("$detailblendfactor").value_or(1.0));
				}
				if (auto color = vmt->Get("$color2"); color && ColourOf(*color))
					material->color = *ColourOf(*color);
				material->alphaTest = vmt->Flag("$alphatest") || vmt->Flag("$translucent");
				material->alphaReference = static_cast<float>(vmt->Number("$alphatestreference").value_or(material->alphaTest && vmt->Flag("$translucent") ? 0.5 : 0.7));
				material->noCull = vmt->Flag("$nocull");
				material->unlit = vmt->shader == "unlitgeneric";
				if (auto bump = vmt->Get("$bumpmap"); bump && !material->unlit)
					material->bump = LoadTexture(*bump);
				material->halfLambert = vmt->Flag("$halflambert");
				material->selfIllum = vmt->Flag("$selfillum");
				if (auto tint = vmt->Get("$selfillumtint"); tint && ColourOf(*tint))
					material->selfIllumTint = *ColourOf(*tint);
				if (auto mask = vmt->Get("$selfillummask"); mask && material->selfIllum)
					material->selfIllumMask = LoadTexture(*mask);
				material->phong = vmt->Flag("$phong") && !material->unlit;
				if (material->phong)
				{
					if (auto exponent = vmt->Get("$phongexponenttexture"))
						material->phongExponentTexture = LoadTexture(*exponent);
					if (auto exponent = vmt->Number("$phongexponent"))
						material->phongExponent = static_cast<float>(*exponent);
					else if (material->phongExponentTexture)
						material->phongExponent = -1.0f;
					material->phongBoost = static_cast<float>(vmt->Number("$phongboost").value_or(1.0));
					if (auto ranges = vmt->Get("$phongfresnelranges"); ranges && ColourOf(*ranges))
						material->phongFresnel = *ColourOf(*ranges);
					if (auto tint = vmt->Get("$phongtint"); tint && ColourOf(*tint))
						material->phongTint = *ColourOf(*tint);
					material->phongBaseMask = vmt->Flag("$basemapalphaphongmask");
					material->phongAlbedoTint = vmt->Flag("$phongalbedotint");
				}
				files.materials.emplace(key, material);
				return material;
			}
			return nullptr;
		}

		std::shared_ptr<Model> LoadModel(std::string_view name)
		{
			auto& files = FilesNow();
			auto key = Normalized(name);
			if (auto found = files.models.find(key); found != files.models.end())
				return found->second;
			if (files.failed.contains(key))
				return nullptr;
			auto base = key.ends_with(".mdl") ? key.substr(0, key.size() - 4) : key;
			auto mdl = ReadGameFile(base + ".mdl");
			auto vvd = ReadGameFile(base + ".vvd");
			auto vtx = ReadGameFile(base + ".dx90.vtx");
			auto studio = mdl && vvd && vtx ? world::ParseStudioModel(*mdl, *vvd, *vtx) : std::unexpected(std::string("its files aren't all there"));
			if (!studio)
			{
				Log::Warning("static props: model {}: {}", key, studio.error());
				files.failed[key] = true;
				return nullptr;
			}
			auto model = std::make_shared<Model>();
			auto lods = static_cast<int>(studio->switchPoints.size());
			if (lods > 1 && studio->switchPoints.back() < 0.0f)
				--lods;
			model->lods.push_back(std::move(*studio));
			for (int lod = 1; lod < lods; ++lod)
			{
				auto more = world::ParseStudioModel(*mdl, *vvd, *vtx, lod);
				if (!more)
				{
					Log::Warning("static props: model {} LOD {}: {}", key, lod, more.error());
					break;
				}
				model->lods.push_back(std::move(*more));
			}
			const auto& first = model->lods.front();
			for (const auto& material : first.materials)
				model->materials.push_back(LoadMaterial(material, first.materialFolders));
			files.models.emplace(key, model);
			return model;
		}

		/// AngleMatrix's rotation for pitch, yaw and roll in degrees, rows
		std::array<std::array<double, 3>, 3> Rotation(const float angles[3])
		{
			constexpr double ToRadians = std::numbers::pi / 180.0;
			double sp = std::sin(angles[0] * ToRadians), cp = std::cos(angles[0] * ToRadians);
			double sy = std::sin(angles[1] * ToRadians), cy = std::cos(angles[1] * ToRadians);
			double sr = std::sin(angles[2] * ToRadians), cr = std::cos(angles[2] * ToRadians);
			return {{{cp * cy, sr * sp * cy - cr * sy, cr * sp * cy + sr * sy},
				{cp * sy, sr * sp * sy + cr * cy, cr * sp * sy - sr * cy},
				{-sp, sr * cp, cr * cp}}};
		}

		void Light(Group& group, std::size_t i, const world::ModelLightState& state)
		{
			for (std::size_t face = 0; face < 6; ++face)
			{
				group.instances[i].cube[face][0] = state.cube.faces[face].x;
				group.instances[i].cube[face][1] = state.cube.faces[face].y;
				group.instances[i].cube[face][2] = state.cube.faces[face].z;
			}
			auto& locals = group.locals[i];
			locals.fill(NoLight);
			for (int k = 0; k < state.count; ++k)
				locals[static_cast<std::size_t>(k)] = state.locals[static_cast<std::size_t>(k)];
		}

		constexpr const char* ShaderSource = R"(
float4 viewProjection[4] : register(c0);
// the placement: the insert's coordinates to the view's frame
float4 placement[3] : register(c4);
float4 sunDirection : register(c7);
float4 sunColour : register(c8);
// x 1 for $halflambert
float4 vsHalfLambert : register(c9);
// the batch's lights, 4 each, in the view's frame: position and type (emittype_t), intensity and exponent, constant,
// linear and quadratic attenuation and stopdot, the way it points and stopdot2
float4 lightTable[192] : register(c10);

struct VsIn
{
	float3 position : POSITION;
	float3 normal : NORMAL;
	float2 uv : TEXCOORD0;
	float4 tangent : TANGENT;
	float4 row0 : TEXCOORD1;
	float4 row1 : TEXCOORD2;
	float4 row2 : TEXCOORD3;
	float3 cubeXPos : TEXCOORD4;
	float3 cubeXNeg : TEXCOORD5;
	float3 cubeYPos : TEXCOORD6;
	float3 cubeYNeg : TEXCOORD7;
	float3 cubeZPos : COLOR0;
	float3 cubeZNeg : COLOR1;
	float fade : BLENDWEIGHT0;
	// slots in the table from 1, 0 the sun, -1 none
	float4 lights : BLENDINDICES0;
};

struct VsOut
{
	float4 position : POSITION;
	// uv, projected z as range fog takes it, the height
	float4 uvFog : TEXCOORD0;
	// the light, or with a bump map the lamps' light; w the fade
	float4 light : TEXCOORD1;
#ifdef BUMP
	// in the insert's axes; normal.w 1 when the sun reaches it, tangent.w the side the binormal is on
	float4 normal : TEXCOORD2;
	float4 tangent : TEXCOORD3;
	// where the lamps' light comes from, in the view's axes
	float3 lampDirection : TEXCOORD4;
	// the cube's 18 values in order, then where it is in x and y
	float4 cube[5] : TEXCOORD5;
#else
	// the sun's light, apart from the rest for its shadow; w where it is in x
	float4 sun : TEXCOORD2;
	// its normal in the view's axes; w where it is in y
	float4 surface : TEXCOORD3;
#endif
};

float Facing(float3 normal, float3 toLight, float halfLambert)
{
	float d = dot(normal, toLight);
	if (halfLambert > 0)
	{
		d = saturate(d * 0.5 + 0.5);
		return d * d;
	}
	return saturate(d);
}

// a local light's colour at a point without the facing term (Engine_WorldLightDistanceFalloff and Engine_WorldLightAngle),
// and the way to it
float3 Reaching(float slot, float3 world, out float3 toLight)
{
	toLight = -sunDirection.xyz;
	if (slot < 0.5)
		return slot < -0.5 ? float3(0, 0, 0) : sunColour.rgb;
	int at = (int)(slot - 0.5) * 4;
	float4 a = lightTable[at];
	float4 b = lightTable[at + 1];
	float4 c = lightTable[at + 2];
	float4 d = lightTable[at + 3];
	float3 delta = a.xyz - world;
	float distanceSq = dot(delta, delta);
	float distance = sqrt(distanceSq);
	toLight = delta / distance;
	float falloff;
	if (a.w < 0.5)
	{
		// emit_surface
		float back = -dot(toLight, d.xyz);
		falloff = back > 0.001 ? back / max(1.0, distanceSq) : 0.0;
	}
	else if (a.w > 3.5)
	{
		// emit_quakelight
		falloff = max(c.y - distance, 0.0);
	}
	else
	{
		falloff = 1.0 / (c.x + c.y * distance + c.z * distanceSq);
		if (a.w > 1.5)
		{
			float back = -dot(toLight, d.xyz);
			float t = saturate((back - d.w) / (c.w - d.w));
			falloff *= back <= d.w ? 0.0 : (b.w == 0 || b.w == 1 ? t : pow(t, b.w));
		}
	}
	return b.rgb * falloff;
}

VsOut Vs(VsIn i)
{
	VsOut o;
	float4 model = float4(i.position, 1.0);
	float4 local = float4(dot(i.row0, model), dot(i.row1, model), dot(i.row2, model), 1.0);
	float4 world = float4(dot(placement[0], local), dot(placement[1], local), dot(placement[2], local), 1.0);
	o.position = float4(dot(viewProjection[0], world), dot(viewProjection[1], world), dot(viewProjection[2], world), dot(viewProjection[3], world));
	o.uvFog = float4(i.uv, o.position.z, world.z);
	float3 normal = normalize(float3(dot(i.row0.xyz, i.normal), dot(i.row1.xyz, i.normal), dot(i.row2.xyz, i.normal)));
	float3 turned = float3(dot(placement[0].xyz, normal), dot(placement[1].xyz, normal), dot(placement[2].xyz, normal));
	float lights[4] = {i.lights.x, i.lights.y, i.lights.z, i.lights.w};
#ifdef BUMP
	float3 tangent = normalize(float3(dot(i.row0.xyz, i.tangent.xyz), dot(i.row1.xyz, i.tangent.xyz), dot(i.row2.xyz, i.tangent.xyz)));
	o.normal = float4(normal, 0.0);
	o.tangent = float4(tangent, i.tangent.w);
	float3 lamps = float3(0, 0, 0);
	float3 lampDirection = float3(0, 0, 0);
	for (int k = 0; k < 4; ++k)
	{
		if (lights[k] > -0.5 && lights[k] < 0.5)
		{
			o.normal.w = 1.0;
			continue;
		}
		float3 toLight;
		float3 colour = Reaching(lights[k], world.xyz, toLight);
		lamps += colour;
		lampDirection += toLight * dot(colour, float3(0.299, 0.587, 0.114));
	}
	o.light = float4(lamps, i.fade);
	o.lampDirection = lampDirection;
	o.cube[0] = float4(i.cubeXPos, i.cubeXNeg.r);
	o.cube[1] = float4(i.cubeXNeg.gb, i.cubeYPos.rg);
	o.cube[2] = float4(i.cubeYPos.b, i.cubeYNeg);
	o.cube[3] = float4(i.cubeZPos, i.cubeZNeg.r);
	o.cube[4] = float4(i.cubeZNeg.gb, world.xy);
#else
	float3 n2 = normal * normal;
	float3 light = n2.x * (normal.x >= 0 ? i.cubeXPos : i.cubeXNeg) + n2.y * (normal.y >= 0 ? i.cubeYPos : i.cubeYNeg) +
		n2.z * (normal.z >= 0 ? i.cubeZPos : i.cubeZNeg);
	float3 sun = float3(0, 0, 0);
	for (int k = 0; k < 4; ++k)
	{
		float3 toLight;
		float3 colour = Reaching(lights[k], world.xyz, toLight) * Facing(turned, toLight, vsHalfLambert.x);
		if (lights[k] > -0.5 && lights[k] < 0.5)
			sun += colour;
		else
			light += colour;
	}
#ifdef UNLIT
	light = float3(1, 1, 1);
	sun = float3(0, 0, 0);
#endif
	o.light = float4(light, i.fade);
	o.sun = float4(sun, world.x);
	o.surface = float4(turned, world.y);
#endif
	return o;
}

sampler2D baseTexture : register(s0);
sampler2D detailTexture : register(s1);
sampler2D bumpTexture : register(s2);
sampler2D selfIllumMask : register(s3);
// $color2
float4 modulation : register(c0);
// x detail scale, y detail blend factor, z alpha test reference, w 1 for $halflambert
float4 detailAndAlpha : register(c1);
// as the shader API sets PSREG_FOG_PARAMS: start / (end - start), the water's height, max density, 1 / (end - start)
float4 fogParams : register(c2);
// linear, w 1 for water's fog
float4 fogColour : register(c3);
// x the eye's height, y the HDR tone mapping scale
float4 eyeAndScale : register(c4);
// $selfillumtint, w 1 when $selfillummask masks it instead of the base's alpha
float4 selfIllum : register(c5);
float4 psSunDirection : register(c6);
float4 psSunColour : register(c7);
// the placement's first two rows, turning the insert's axes into the view's
float4 psPlacement[2] : register(c8);
// in the view's frame
float4 psEye : register(c10);
// x $phongexponent, negative for the exponent texture's; y $phongboost; z 1 for $basemapalphaphongmask; w 1 for
// $phongalbedotint
float4 phongTerms : register(c11);
float4 phongFresnel : register(c12);
float4 phongTint : register(c13);
sampler2D phongExponent : register(s4);

// common_ps_fxc.h's CalcPixelFogFactor and BlendPixelFog
float3 Fogged(float3 colour, VsOut i)
{
	float projectedZ = i.uvFog.z;
	float height = i.uvFog.w;
	if (fogColour.w > 0)
	{
		float underWater = saturate((fogParams.y - height) / (eyeAndScale.x - height));
		return lerp(colour, fogColour.rgb, saturate(underWater * projectedZ * fogParams.w));
	}
	float fog = saturate(min(fogParams.z, projectedZ * fogParams.w - fogParams.x));
	return lerp(colour, fogColour.rgb, fog * fog);
}

// how much of the sun reaches a point in the view's frame by the shadow atlas, all of it without one
float SunReaching(float3 at, float3 surface)
{
	if (g_GmxSunColour.w <= 0)
		return 1.0;
	float level;
	return GmxSunShadow(at, surface, level);
}

struct DepthOut
{
	float4 position : POSITION;
	float2 uv : TEXCOORD0;
};

// the sun's shadow tiles: depth alone, through viewProjection
DepthOut VsDepth(VsIn i)
{
	DepthOut o;
	float4 model = float4(i.position, 1.0);
	float4 local = float4(dot(i.row0, model), dot(i.row1, model), dot(i.row2, model), 1.0);
	float4 world = float4(dot(placement[0], local), dot(placement[1], local), dot(placement[2], local), 1.0);
	o.position = float4(dot(viewProjection[0], world), dot(viewProjection[1], world), dot(viewProjection[2], world), dot(viewProjection[3], world));
	o.uv = i.uv;
	return o;
}

// a 4x4 Bayer matrix from two 2x2 ones, (2x + 3y) mod 4
float Dither(float2 pixel)
{
	float2 fine = fmod(floor(pixel), 2.0);
	float2 coarse = fmod(floor(pixel * 0.5), 2.0);
	float rank = 4.0 * fmod(2.0 * fine.x + 3.0 * fine.y, 4.0) + fmod(2.0 * coarse.x + 3.0 * coarse.y, 4.0);
	return (rank + 0.5) / 16.0;
}

float4 Ps(VsOut i, float2 pixel : VPOS) : COLOR
{
	// fading out drops pixels instead of blending
	clip(i.light.w - Dither(pixel));
	float2 uv = i.uvFog.xy;
	float4 albedo = tex2D(baseTexture, uv);
#if defined(ALPHATEST) && !defined(SELFILLUM)
	clip(albedo.a - detailAndAlpha.z);
#endif
#ifdef DETAIL
	float3 detail = tex2D(detailTexture, uv * detailAndAlpha.x).rgb;
	albedo.rgb *= lerp(float3(1, 1, 1), 2.0 * detail, detailAndAlpha.y);
#endif
	albedo.rgb *= modulation.rgb;
#ifdef BUMP
	float4 bumpTexel = tex2D(bumpTexture, uv);
	float3 bumped = bumpTexel.xyz * 2.0 - 1.0;
	float3 binormal = cross(i.normal.xyz, i.tangent.xyz) * i.tangent.w;
	float3 normal = normalize(bumped.x * i.tangent.xyz + bumped.y * binormal + bumped.z * i.normal.xyz);
	float3 cube[6] = {i.cube[0].xyz, float3(i.cube[0].w, i.cube[1].xy), float3(i.cube[1].zw, i.cube[2].x), i.cube[2].yzw, i.cube[3].xyz,
		float3(i.cube[3].w, i.cube[4].xy)};
	float3 n2 = normal * normal;
	float3 light = n2.x * (normal.x >= 0 ? cube[0] : cube[1]) + n2.y * (normal.y >= 0 ? cube[2] : cube[3]) +
		n2.z * (normal.z >= 0 ? cube[4] : cube[5]);
	float3 turned = float3(dot(psPlacement[0].xyz, normal), dot(psPlacement[1].xyz, normal), normal.z);
	float3 surface = float3(dot(psPlacement[0].xyz, i.normal.xyz), dot(psPlacement[1].xyz, i.normal.xyz), i.normal.z);
	float sunReach = i.normal.w * SunReaching(float3(i.cube[4].zw, i.uvFog.w), surface);
	light += sunReach * psSunColour.rgb * Facing(turned, -psSunDirection.xyz, detailAndAlpha.w);
	float lampLength = length(i.lampDirection);
	if (lampLength > 0)
		light += i.light.rgb * Facing(turned, i.lampDirection / lampLength, detailAndAlpha.w);
#else
	float3 light = i.light.rgb + i.sun.rgb * SunReaching(float3(i.sun.w, i.surface.w, i.uvFog.w), normalize(i.surface.xyz));
#endif
	float3 colour = albedo.rgb * light;
#ifdef PHONG
	// SpecularAndRimTerms and the three-range Fresnel, for the sun and the lamps
	float3 position = float3(i.cube[4].zw, i.uvFog.w);
	float3 toEye = normalize(psEye.xyz - position);
	float3 reflected = reflect(-toEye, turned);
	float4 exponentTexel = tex2D(phongExponent, uv);
	float exponent = phongTerms.x >= 0 ? phongTerms.x : exponentTexel.r * 149.0 + 1.0;
	float3 toSun = -psSunDirection.xyz;
	float3 specular = sunReach * psSunColour.rgb * pow(saturate(dot(reflected, toSun)), exponent) * saturate(dot(turned, toSun));
	if (lampLength > 0)
	{
		float3 toLamps = i.lampDirection / lampLength;
		specular += i.light.rgb * pow(saturate(dot(reflected, toLamps)), exponent) * saturate(dot(turned, toLamps));
	}
	float edge = saturate(1.0 - dot(turned, toEye));
	edge *= edge;
	float fresnel = edge > 0.5 ? lerp(phongFresnel.y, phongFresnel.z, 2.0 * edge - 1.0) : lerp(phongFresnel.x, phongFresnel.y, 2.0 * edge);
	float specularMask = phongTerms.z > 0.5 ? albedo.a : bumpTexel.a;
	float3 tint = phongTerms.w > 0.5 ? lerp(float3(1, 1, 1), albedo.rgb, exponentTexel.g) : phongTint.rgb;
	colour += specular * specularMask * fresnel * phongTerms.y * tint;
#endif
#ifdef SELFILLUM
	float3 mask = lerp(albedo.aaa, tex2D(selfIllumMask, uv).rgb, selfIllum.w);
	colour = lerp(colour, selfIllum.rgb * albedo.rgb, mask);
#endif
	return float4(Fogged(colour * eyeAndScale.y, i), 1.0);
}

float4 PsDepth(DepthOut i) : COLOR
{
#ifdef ALPHATEST
	clip(tex2D(baseTexture, i.uv).a - detailAndAlpha.z);
#endif
	return float4(0, 0, 0, 0);
}
)";

		using D3DCompileFn = HRESULT(WINAPI*)(const void*, SIZE_T, const char*, const D3D_SHADER_MACRO*, void*, const char*, const char*, UINT,
			UINT, ID3DBlob**, ID3DBlob**);

		enum PixelVariant : unsigned
		{
			DetailVariant = 1,
			AlphaTestVariant = 2,
			UnlitVariant = 4,
			BumpVariant = 8,
			SelfIllumVariant = 16,
			PhongVariant = 32,
			Variants = 64,
		};

		/// Lit, unlit and bumped
		constexpr std::array<unsigned, 3> VertexVariants = {0u, UnlitVariant, BumpVariant};

		/// The vertex shader's light table: where it starts, and how many lights it holds
		constexpr UINT LightTableRegister = 10;
		constexpr std::size_t LightTableSize = 48;
		constexpr std::size_t LightTableFloats = 16;

		/// Render thread
		struct Gpu
		{
			bool tried = false;
			bool failed = false;
			D3DCompileFn compile = nullptr;
			IDirect3DVertexDeclaration9* declaration = nullptr;
			/// By VertexVariants
			std::array<IDirect3DVertexShader9*, VertexVariants.size()> vertexShaders{};
			std::array<IDirect3DPixelShader9*, Variants> pixelShaders{};
			std::array<bool, Variants> pixelTried{};
			/// The sun's tiles: depth alone, then with alpha test
			IDirect3DVertexShader9* depthVertex = nullptr;
			std::array<IDirect3DPixelShader9*, 2> depthPixel{};
			bool depthTried = false;
			/// The instances drawn in a pass, filled again each pass
			IDirect3DVertexBuffer9* instances = nullptr;
			std::size_t capacity = 0;
			std::vector<Instance> staged;
			/// The batches' light tables, LightTableFloats a light
			std::vector<float> lightTables;
		};

		Gpu& GpuNow()
		{
			static Gpu gpu;
			return gpu;
		}

		/// With -gmx_island_stats, on the render thread: draws, instances and meshes left out, logged every few seconds
		struct Stats
		{
			bool on = platform::HasLaunchOption("-gmx_island_stats");
			std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
			long long passes = 0;
			long long draws = 0;
			long long instances = 0;
			long long culled = 0;
			long long faded = 0;
			long long skipped = 0;
			/// Props drawn at each LOD
			std::array<long long, 8> lods{};
		};

		Stats& StatsNow()
		{
			static Stats stats;
			return stats;
		}

		ID3DBlob* Compile(Gpu& gpu, const char* entry, const char* target, unsigned variant)
		{
			std::vector<D3D_SHADER_MACRO> macros;
			if (variant & DetailVariant)
				macros.push_back({"DETAIL", "1"});
			if (variant & AlphaTestVariant)
				macros.push_back({"ALPHATEST", "1"});
			if (variant & UnlitVariant)
				macros.push_back({"UNLIT", "1"});
			if (variant & BumpVariant)
				macros.push_back({"BUMP", "1"});
			if (variant & SelfIllumVariant)
				macros.push_back({"SELFILLUM", "1"});
			if (variant & PhongVariant)
				macros.push_back({"PHONG", "1"});
			macros.push_back({nullptr, nullptr});
			// the sun's shadow, as the world's shaders read it
			static const std::string source = shaders::EmbeddedSources()("gmx_sun_fxc.h").value_or("") + ShaderSource;
			ID3DBlob* code = nullptr;
			ID3DBlob* errors = nullptr;
			if (FAILED(gpu.compile(source.data(), source.size(), "gmx static props", macros.data(), nullptr, entry, target, 0, 0, &code, &errors)))
			{
				Log::Error("static props: {} {} didn't compile: {}", entry, variant,
					errors ? static_cast<const char*>(errors->GetBufferPointer()) : "no message");
				if (errors)
					errors->Release();
				return nullptr;
			}
			if (errors)
				errors->Release();
			return code;
		}

		bool MakeShared(Gpu& gpu, IDirect3DDevice9& device)
		{
			if (gpu.tried)
				return !gpu.failed;
			gpu.tried = true;
			gpu.failed = true;
			auto* compiler = LoadLibraryA("d3dcompiler_47.dll");
			gpu.compile = compiler ? reinterpret_cast<D3DCompileFn>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
			if (!gpu.compile)
			{
				Log::Error("static props: no d3dcompiler_47.dll, they aren't drawn");
				return false;
			}
			for (std::size_t v = 0; v < VertexVariants.size(); ++v)
			{
				auto* code = Compile(gpu, "Vs", "vs_3_0", VertexVariants[v]);
				if (!code)
					return false;
				auto made = device.CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &gpu.vertexShaders[v]);
				code->Release();
				if (FAILED(made))
				{
					Log::Error("static props: vertex shader {} wasn't made ({:#x}), they aren't drawn", v, static_cast<unsigned>(made));
					return false;
				}
			}
			const D3DVERTEXELEMENT9 elements[] = {
				{0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
				{0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0},
				{0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
				{0, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TANGENT, 0},
				{1, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1},
				{1, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2},
				{1, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3},
				{1, 48, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4},
				{1, 60, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 5},
				{1, 72, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 6},
				{1, 84, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 7},
				{1, 96, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
				{1, 108, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1},
				{1, 120, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT, 0},
				{1, 124, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDINDICES, 0},
				D3DDECL_END(),
			};
			if (auto made = device.CreateVertexDeclaration(elements, &gpu.declaration); FAILED(made))
			{
				Log::Error("static props: their vertex declaration wasn't made ({:#x}), they aren't drawn", static_cast<unsigned>(made));
				return false;
			}
			gpu.failed = false;
			return true;
		}

		IDirect3DPixelShader9* PixelShader(Gpu& gpu, IDirect3DDevice9& device, unsigned variant)
		{
			if (!gpu.pixelTried[variant])
			{
				gpu.pixelTried[variant] = true;
				if (auto* code = Compile(gpu, "Ps", "ps_3_0", variant))
				{
					device.CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &gpu.pixelShaders[variant]);
					code->Release();
				}
			}
			return gpu.pixelShaders[variant];
		}

		/// The depth shaders, made the first time. False when they can't be
		bool MakeDepthShaders(Gpu& gpu, IDirect3DDevice9& device)
		{
			if (!gpu.depthTried)
			{
				gpu.depthTried = true;
				if (auto* code = Compile(gpu, "VsDepth", "vs_3_0", 0))
				{
					device.CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &gpu.depthVertex);
					code->Release();
				}
				for (unsigned alphaTest = 0; alphaTest < 2; ++alphaTest)
				{
					if (auto* code = Compile(gpu, "PsDepth", "ps_3_0", alphaTest ? AlphaTestVariant : 0u))
					{
						device.CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), &gpu.depthPixel[alphaTest]);
						code->Release();
					}
				}
			}
			return gpu.depthVertex && gpu.depthPixel[0] && gpu.depthPixel[1];
		}

		template <class Buffer, class Make>
		Buffer* Filled(IDirect3DDevice9& device, const void* data, std::size_t bytes, Make make)
		{
			Buffer* buffer = nullptr;
			if (bytes == 0 || FAILED(make(device, static_cast<UINT>(bytes), &buffer)))
				return nullptr;
			void* to = nullptr;
			if (FAILED(buffer->Lock(0, static_cast<UINT>(bytes), &to, 0)))
			{
				buffer->Release();
				return nullptr;
			}
			std::memcpy(to, data, bytes);
			buffer->Unlock();
			return buffer;
		}

		IDirect3DVertexBuffer9* VertexBuffer(IDirect3DDevice9& device, const void* data, std::size_t bytes)
		{
			return Filled<IDirect3DVertexBuffer9>(device, data, bytes, [](IDirect3DDevice9& d, UINT size, IDirect3DVertexBuffer9** out) {
				return d.CreateVertexBuffer(size, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, out, nullptr);
			});
		}

		/// Through a system memory copy, which UpdateTexture moves over: a default pool texture can't be locked
		bool MakeTexture(IDirect3DDevice9& device, Texture& texture)
		{
			if (texture.gpu || texture.failed)
				return texture.gpu != nullptr;
			const auto& image = texture.image;
			D3DFORMAT format = D3DFMT_A8R8G8B8;
			switch (image.format)
			{
			case world::TexelFormat::Dxt1: format = D3DFMT_DXT1; break;
			case world::TexelFormat::Dxt3: format = D3DFMT_DXT3; break;
			case world::TexelFormat::Dxt5: format = D3DFMT_DXT5; break;
			case world::TexelFormat::Bgra8: break;
			}
			auto levels = static_cast<UINT>(image.mips.size());
			IDirect3DTexture9* staging = nullptr;
			texture.failed = true;
			if (FAILED(device.CreateTexture(static_cast<UINT>(image.width), static_cast<UINT>(image.height), levels, 0, format, D3DPOOL_SYSTEMMEM,
					&staging, nullptr)))
				return false;
			for (UINT level = 0; level < levels; ++level)
			{
				D3DLOCKED_RECT rect{};
				if (FAILED(staging->LockRect(level, &rect, nullptr, 0)))
				{
					staging->Release();
					return false;
				}
				int height = std::max(1, image.height >> level);
				int rows = image.format == world::TexelFormat::Bgra8 ? height : std::max(1, (height + 3) / 4);
				const auto& bytes = image.mips[level];
				auto rowBytes = bytes.size() / static_cast<std::size_t>(rows);
				for (int r = 0; r < rows; ++r)
					std::memcpy(static_cast<std::uint8_t*>(rect.pBits) + static_cast<std::size_t>(r) * static_cast<std::size_t>(rect.Pitch),
						bytes.data() + static_cast<std::size_t>(r) * rowBytes, rowBytes);
				staging->UnlockRect(level);
			}
			IDirect3DTexture9* gpu = nullptr;
			if (SUCCEEDED(device.CreateTexture(static_cast<UINT>(image.width), static_cast<UINT>(image.height), levels, 0, format, D3DPOOL_DEFAULT,
					&gpu, nullptr)) &&
				SUCCEEDED(device.UpdateTexture(staging, gpu)))
			{
				texture.gpu = gpu;
				texture.failed = false;
			}
			else if (gpu)
				gpu->Release();
			staging->Release();
			return texture.gpu != nullptr;
		}

		float SrgbToLinear(float c)
		{
			return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}

		/// The pixel shader's c2 to c4 for the view being drawn, as CShaderAPIDx8's SetPixelShaderFogParams and
		/// UpdatePixelFogColorConstant make them with sRGB writes on. Main thread
		std::array<float, 12> FogConstants()
		{
			auto fog = CurrentFog().value_or(ViewFog{});
			float scale = ToneMappingScale();
			std::array<float, 12> out{};
			// no fog: the factor comes out 0
			out[2] = 1.0f;
			out[8] = CurrentEye().value_or(std::array<float, 3>{})[2];
			out[9] = scale;
			if (fog.mode == FogMode::None)
				return out;
			float range = fog.end != fog.start ? 1.0f / (fog.end - fog.start) : 1.0f;
			bool water = fog.mode == FogMode::LinearBelowFogZ;
			out[0] = water ? 0.0f : fog.start * range;
			out[1] = fog.fogZ;
			out[2] = water ? 1.0f : std::clamp(fog.maxDensity, 0.0f, 1.0f);
			out[3] = range;
			// integer HDR tone maps in the shaders, so the fog does too
			float hdr = CurrentHdrType() == 1 ? scale : 1.0f;
			for (std::size_t c = 0; c < 3; ++c)
				out[4 + c] = SrgbToLinear(fog.colour[c] / 255.0f) * hdr;
			out[7] = water ? 1.0f : 0.0f;
			return out;
		}

		bool MakeModel(IDirect3DDevice9& device, Model& model)
		{
			if (model.gpuMade)
				return !model.gpu.empty();
			model.gpuMade = true;
			for (const auto& lod : model.lods)
			{
				auto& meshes = model.gpu.emplace_back();
				for (const auto& mesh : lod.meshes)
				{
					GpuMesh made;
					made.vertices = VertexBuffer(device, mesh.vertices.data(), mesh.vertices.size() * sizeof(world::StudioVertex));
					made.indices = Filled<IDirect3DIndexBuffer9>(device, mesh.indices.data(), mesh.indices.size() * 2,
						[](IDirect3DDevice9& d, UINT size, IDirect3DIndexBuffer9** out) {
							return d.CreateIndexBuffer(size, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, out, nullptr);
						});
					meshes.push_back(made);
				}
			}
			return true;
		}
	}

	class StaticProps
	{
	public:
		std::vector<Group> groups;
		/// The insert's lights, which the groups' locals index
		std::vector<world::ModelLight> lights;
	};

	namespace
	{
		/// An insert placement's props, and the move from its coordinates to the view's frame as 3 rows
		struct Placed
		{
			std::shared_ptr<const StaticProps> props;
			std::array<float, 12> rows;
		};

		/// A group's props at one LOD, gpu.staged's [first, first + count), and the lights they find in gpu.lightTables
		struct Batch
		{
			const Placed* placed = nullptr;
			const Group* group = nullptr;
			std::size_t lod = 0;
			UINT first = 0;
			UINT count = 0;
			std::size_t tableFirst = 0;
			std::size_t tableLights = 0;
		};

		constexpr std::size_t MaxLods = 8;

		/// A light in the vertex shader's table, in the view's frame
		void PutLight(std::vector<float>& table, const world::ModelLight& light, const std::array<float, 12>& r)
		{
			auto x = static_cast<float>(light.origin.x), y = static_cast<float>(light.origin.y), z = static_cast<float>(light.origin.z);
			const auto& n = light.normal;
			table.insert(table.end(), {r[0] * x + r[1] * y + r[2] * z + r[3], r[4] * x + r[5] * y + r[6] * z + r[7], r[8] * x + r[9] * y + r[10] * z + r[11],
										  static_cast<float>(light.type), light.intensity.x, light.intensity.y, light.intensity.z, light.exponent,
										  light.constantAttn, light.linearAttn, light.quadraticAttn, light.stopdot, r[0] * n.x + r[1] * n.y + r[2] * n.z,
										  r[4] * n.x + r[5] * n.y + r[6] * n.z, r[8] * n.x + r[9] * n.y + r[10] * n.z, light.stopdot2});
		}

		/// The props in view into gpu.staged, each at the LOD the engine would draw it at, and their lights into
		/// gpu.lightTables, a new batch when a table is full. Render thread
		std::vector<Batch> Choose(Gpu& gpu, IDirect3DDevice9& device, const std::vector<Placed>& placed, const std::array<float, 16>& m,
			const std::array<float, 3>& eye)
		{
			auto& stats = StatsNow();
			gpu.staged.clear();
			gpu.lightTables.clear();
			std::vector<Batch> batches;
			D3DVIEWPORT9 viewport{};
			device.GetViewport(&viewport);
			// ComputePixelWidthOfSphere(origin, 0.5) is this over the origin's w
			float pixelsAtOne = static_cast<float>(viewport.Height) * std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
			// left, right, bottom, top, near and far, from the rows
			std::array<std::array<float, 4>, 6> planes{};
			for (std::size_t k = 0; k < 4; ++k)
			{
				planes[0][k] = m[12 + k] + m[k];
				planes[1][k] = m[12 + k] - m[k];
				planes[2][k] = m[12 + k] + m[4 + k];
				planes[3][k] = m[12 + k] - m[4 + k];
				planes[4][k] = m[8 + k];
				planes[5][k] = m[12 + k] - m[8 + k];
			}
			for (auto& plane : planes)
			{
				float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
				if (length > 0.0f)
				{
					for (auto& value : plane)
						value /= length;
				}
			}
			// each prop and its fade
			std::array<std::vector<std::pair<UINT, float>>, MaxLods> chosen;
			// the lights in the batch being filled, by their table slot less one
			std::vector<int> table;
			for (const auto& place : placed)
			{
				const auto& r = place.rows;
				auto toView = [&](double x, double y, double z) {
					auto fx = static_cast<float>(x), fy = static_cast<float>(y), fz = static_cast<float>(z);
					return std::array<float, 3>{r[0] * fx + r[1] * fy + r[2] * fz + r[3], r[4] * fx + r[5] * fy + r[6] * fz + r[7],
						r[8] * fx + r[9] * fy + r[10] * fz + r[11]};
				};
				for (const auto& group : place.props->groups)
				{
					auto& model = *group.model;
					if (!MakeModel(device, model))
						continue;
					auto lods = static_cast<int>(std::min(model.lods.size(), MaxLods));
					for (auto& list : chosen)
						list.clear();
					for (std::size_t i = 0; i < group.instances.size(); ++i)
					{
						const auto& at = group.lightAt[i];
						auto middle = toView(at.x, at.y, at.z);
						bool inView = true;
						for (const auto& p : planes)
						{
							if (p[0] * middle[0] + p[1] * middle[1] + p[2] * middle[2] + p[3] < -group.radii[i])
							{
								inView = false;
								break;
							}
						}
						if (!inView)
						{
							++stats.culled;
							continue;
						}
						const auto& rows = group.instances[i].rows;
						auto origin = toView(rows[0][3], rows[1][3], rows[2][3]);
						float dx = origin[0] - eye[0], dy = origin[1] - eye[1], dz = origin[2] - eye[2];
						int alpha = AlphaAt(group.fades[i], dx * dx + dy * dy + dz * dz);
						if (alpha == 0)
						{
							++stats.faded;
							continue;
						}
						float w = m[12] * origin[0] + m[13] * origin[1] + m[14] * origin[2] + m[15];
						float metric = w > 0.001f && pixelsAtOne > 0.0f ? 100.0f * w / pixelsAtOne : 0.0f;
						chosen[static_cast<std::size_t>(world::LodForMetric(model.lods.front(), lods, metric))].push_back(
							{static_cast<UINT>(i), static_cast<float>(alpha) / 255.0f});
					}
					for (std::size_t lod = 0; lod < chosen.size(); ++lod)
					{
						if (chosen[lod].empty())
							continue;
						auto open = [&] {
							table.clear();
							batches.push_back({&place, &group, lod, static_cast<UINT>(gpu.staged.size()), 0, gpu.lightTables.size() / LightTableFloats, 0});
						};
						open();
						for (auto [i, fade] : chosen[lod])
						{
							const auto& locals = group.locals[i];
							std::size_t unseen = 0;
							for (auto light : locals)
							{
								if (light >= 0 && std::ranges::find(table, light) == table.end())
									++unseen;
							}
							if (table.size() + unseen > LightTableSize)
								open();
							auto& instance = gpu.staged.emplace_back(group.instances[i]);
							instance.fade = fade;
							for (std::size_t k = 0; k < locals.size(); ++k)
							{
								auto light = locals[k];
								if (light == NoLight)
									instance.lights[k] = -1.0f;
								else if (light == world::SunLight)
									instance.lights[k] = 0.0f;
								else
								{
									auto slot = std::ranges::find(table, light);
									if (slot == table.end())
									{
										table.push_back(light);
										PutLight(gpu.lightTables, place.props->lights[static_cast<std::size_t>(light)], r);
										slot = table.end() - 1;
									}
									instance.lights[k] = static_cast<float>(slot - table.begin() + 1);
								}
							}
							++batches.back().count;
							batches.back().tableLights = table.size();
						}
					}
				}
			}
			return batches;
		}

		/// gpu.staged into gpu.instances. False with nothing to draw. Render thread
		bool Upload(Gpu& gpu, IDirect3DDevice9& device)
		{
			if (gpu.staged.empty())
				return false;
			if (gpu.staged.size() > gpu.capacity)
			{
				if (gpu.instances)
					gpu.instances->Release();
				gpu.instances = nullptr;
				gpu.capacity = std::max(gpu.staged.size(), gpu.capacity * 2);
				if (FAILED(device.CreateVertexBuffer(static_cast<UINT>(gpu.capacity * sizeof(Instance)), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
						D3DPOOL_DEFAULT, &gpu.instances, nullptr)))
				{
					gpu.instances = nullptr;
					gpu.capacity = 0;
					return false;
				}
			}
			auto bytes = static_cast<UINT>(gpu.staged.size() * sizeof(Instance));
			void* to = nullptr;
			if (FAILED(gpu.instances->Lock(0, bytes, &to, D3DLOCK_DISCARD)))
				return false;
			std::memcpy(to, gpu.staged.data(), bytes);
			gpu.instances->Unlock();
			return true;
		}

		/// Lights reach everything
		bool Unblocked(int, const math::Vector3d&)
		{
			return true;
		}
	}

	world::Sun SunOf(const world::SkyLight& sky)
	{
		auto d = math::Normalized(sky.direction);
		return {{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)},
			{static_cast<float>(sky.sun.x / 255.0), static_cast<float>(sky.sun.y / 255.0), static_cast<float>(sky.sun.z / 255.0)}};
	}

	std::shared_ptr<const StaticProps> StaticPropsOf(const gmxbsp::Map& map, std::span<const world::Prop> more,
		const world::ModelLighting& lighting, const std::optional<world::Sun>& sun)
	{
		const auto& data = map.staticProps;
		if (data.props.empty() && more.empty())
			return nullptr;
		auto props = std::make_shared<StaticProps>();
		std::map<std::pair<std::string, int>, std::size_t, std::less<>> groupOf;
		auto add = [&](std::string_view name, int skin, const math::Vector3d& origin, const float angles[3], double scale, Fade fade) {
			auto key = std::pair(std::string(name), skin);
			auto found = groupOf.find(key);
			if (found == groupOf.end())
			{
				auto model = LoadModel(name);
				if (!model)
					return;
				found = groupOf.emplace(std::move(key), props->groups.size()).first;
				props->groups.push_back({.model = model, .skin = skin});
			}
			auto& group = props->groups[found->second];
			auto rotation = Rotation(angles);
			Instance instance{};
			for (std::size_t r = 0; r < 3; ++r)
			{
				for (std::size_t c = 0; c < 3; ++c)
					instance.rows[r][c] = static_cast<float>(rotation[r][c] * scale);
				instance.rows[r][3] = static_cast<float>(origin[r]);
			}
			group.instances.push_back(instance);
			// light where the engine takes it: the middle of the prop's bounds
			const auto& bounds = group.model->lods.front().bounds;
			auto middle = (bounds.min + bounds.max) * 0.5 * scale;
			auto at = origin;
			for (std::size_t r = 0; r < 3; ++r)
				at[r] += rotation[r][0] * middle.x + rotation[r][1] * middle.y + rotation[r][2] * middle.z;
			group.lightAt.push_back(at);
			group.radii.push_back(static_cast<float>(math::Length(bounds.max - bounds.min) * 0.5 * scale));
			double top = -1e300;
			for (int corner = 0; corner < 8; ++corner)
			{
				math::Vector3d point{corner & 1 ? bounds.max.x : bounds.min.x, corner & 2 ? bounds.max.y : bounds.min.y,
					corner & 4 ? bounds.max.z : bounds.min.z};
				point = point * scale;
				top = std::max(top, origin.z + rotation[2][0] * point.x + rotation[2][1] * point.y + rotation[2][2] * point.z);
			}
			group.tops.push_back(top);
			group.fades.push_back(fade);
			group.locals.emplace_back();
		};
		// the 3D skybox's aren't drawn, as its faces aren't
		auto skybox = world::SkyboxArea(map);
		for (const auto& prop : data.props)
		{
			if (prop.propType >= data.names.size())
				continue;
			math::Vector3d origin{prop.origin[0], prop.origin[1], prop.origin[2]};
			if (skybox >= 0)
			{
				auto leaf = world::LeafAt(map, origin);
				if (leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size() && map.leafs[static_cast<std::size_t>(leaf)].area == skybox)
					continue;
			}
			const auto& name = data.names[prop.propType];
			add(std::string_view(name.data(), strnlen(name.data(), name.size())), prop.skin, origin, prop.angles,
				prop.uniformScale > 0.0f ? prop.uniformScale : 1.0, FadeOf((prop.flags & StaticPropFades) != 0, prop.fadeMinDist, prop.fadeMaxDist));
		}
		for (const auto& prop : more)
		{
			const float angles[3] = {prop.angles.x, prop.angles.y, prop.angles.z};
			// as vbsp turns prop_static's keys into the lump's
			auto fade = FadeOf(prop.fadeMax > 0.0f, prop.fadeMin < 0.0f ? prop.fadeMax : prop.fadeMin, prop.fadeMax);
			add(prop.model, prop.skin, prop.origin, angles, prop.scale > 0.0f ? prop.scale : 1.0, fade);
		}
		if (props->groups.empty())
			return nullptr;
		props->lights = lighting.Lights();
		// until the relighter traces them, nothing blocks a light
		for (auto& group : props->groups)
		{
			for (std::size_t i = 0; i < group.instances.size(); ++i)
				Light(group, i, world::LightModel(lighting, group.lightAt[i], sun, Unblocked));
		}
		return props;
	}

	std::size_t PropCount(const StaticProps& props)
	{
		std::size_t count = 0;
		for (const auto& group : props.groups)
			count += group.instances.size();
		return count;
	}

	std::vector<math::Vector3d> LightingPoints(const StaticProps& props)
	{
		std::vector<math::Vector3d> points;
		for (const auto& group : props.groups)
			points.insert(points.end(), group.lightAt.begin(), group.lightAt.end());
		return points;
	}

	std::vector<double> PropTops(const StaticProps& props)
	{
		std::vector<double> tops;
		for (const auto& group : props.groups)
			tops.insert(tops.end(), group.tops.begin(), group.tops.end());
		return tops;
	}

	std::shared_ptr<const StaticProps> Relit(const StaticProps& props, std::span<const world::ModelLightState> states)
	{
		return Relit(props, states, props.lights);
	}

	std::shared_ptr<const StaticProps> Relit(const StaticProps& props, std::span<const world::ModelLightState> states,
		std::vector<world::ModelLight> lights)
	{
		auto relit = std::make_shared<StaticProps>(props);
		relit->lights = std::move(lights);
		std::size_t next = 0;
		for (auto& group : relit->groups)
		{
			for (std::size_t i = 0; i < group.instances.size() && next < states.size(); ++i)
				Light(group, i, states[next++]);
		}
		return relit;
	}

	namespace
	{
		std::vector<Placed> PlacedOf(std::span<const PropPlacement> placements)
		{
			auto frame = engine::ClientFrame().value_or(math::Vector3d{});
			std::vector<Placed> placed;
			for (const auto& placement : placements)
			{
				if (!placement.props)
					continue;
				// counter-clockwise quarter turns about z, then the move into the view's frame
				int turns = ((placement.quarterTurns % 4) + 4) % 4;
				float c = turns == 0 ? 1.0f : turns == 2 ? -1.0f : 0.0f;
				float s = turns == 1 ? 1.0f : turns == 3 ? -1.0f : 0.0f;
				auto offset = placement.origin - frame;
				placed.push_back({placement.props, {c, -s, 0.0f, static_cast<float>(offset.x), s, c, 0.0f, static_cast<float>(offset.y), 0.0f,
											  0.0f, 1.0f, static_cast<float>(offset.z)}});
			}
			return placed;
		}
	}

	void DrawStaticPropDepth(std::span<const PropPlacement> placements, const std::array<float, 16>& clip, const std::array<int, 4>& viewport)
	{
		auto placed = PlacedOf(placements);
		if (placed.empty())
			return;
		auto eye = CurrentEye().value_or(std::array<float, 3>{});
		OnRenderThread([placed = std::move(placed), clip, eye, viewport](IDirect3DDevice9& device) {
			auto& gpu = GpuNow();
			if (!MakeShared(gpu, device) || !MakeDepthShaders(gpu, device))
				return;
			// the shader API may not have put its viewport on the device yet, and a new render target resets it to the whole
			// target
			D3DVIEWPORT9 rectangle{static_cast<DWORD>(viewport[0]), static_cast<DWORD>(viewport[1]), static_cast<DWORD>(viewport[2]),
				static_cast<DWORD>(viewport[3]), 0.0f, 1.0f};
			device.SetViewport(&rectangle);
			device.SetVertexDeclaration(gpu.declaration);
			device.SetVertexShaderConstantF(0, clip.data(), 4);
			device.SetVertexShader(gpu.depthVertex);
			device.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			device.SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			device.SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device.SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			device.SetRenderState(D3DRS_STENCILENABLE, FALSE);
			device.SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			device.SetRenderState(D3DRS_FOGENABLE, FALSE);
			device.SetRenderState(D3DRS_COLORWRITEENABLE, 0);
			device.SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
			device.SetRenderState(D3DRS_DEPTHBIAS, 0);
			// both sides, as the engine's shadow depth draws them
			device.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			device.SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
			device.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
			device.SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
			auto batches = Choose(gpu, device, placed, clip, eye);
			if (!Upload(gpu, device))
				return;
			const Placed* placedNow = nullptr;
			for (const auto& batch : batches)
			{
				if (batch.placed != placedNow)
				{
					placedNow = batch.placed;
					device.SetVertexShaderConstantF(4, placedNow->rows.data(), 3);
				}
				const auto& group = *batch.group;
				auto& model = *group.model;
				const auto& lod = model.lods[batch.lod];
				const auto& gpuMeshes = model.gpu[batch.lod];
				device.SetStreamSource(1, gpu.instances, batch.first * static_cast<UINT>(sizeof(Instance)), sizeof(Instance));
				device.SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1u);
				for (std::size_t m = 0; m < lod.meshes.size() && m < gpuMeshes.size(); ++m)
				{
					const auto& mesh = lod.meshes[m];
					const auto& buffers = gpuMeshes[m];
					auto materialIndex = static_cast<std::size_t>(world::MaterialOf(lod, mesh, group.skin));
					const auto* material = materialIndex < model.materials.size() ? model.materials[materialIndex].get() : nullptr;
					if (!material || !buffers.vertices || !buffers.indices)
						continue;
					bool alphaTest = material->alphaTest && material->base && MakeTexture(device, *material->base);
					device.SetPixelShader(gpu.depthPixel[alphaTest ? 1 : 0]);
					if (alphaTest)
					{
						const float detailAndAlpha[4] = {0.0f, 0.0f, material->alphaReference, 0.0f};
						device.SetPixelShaderConstantF(1, detailAndAlpha, 1);
						device.SetTexture(0, material->base->gpu);
					}
					device.SetStreamSource(0, buffers.vertices, 0, sizeof(world::StudioVertex));
					device.SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | batch.count);
					device.SetIndices(buffers.indices);
					device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, static_cast<UINT>(mesh.vertices.size()), 0,
						static_cast<UINT>(mesh.indices.size() / 3));
				}
			}
			device.SetStreamSource(1, nullptr, 0, 0);
		});
	}

	void DrawStaticProps(std::span<const PropPlacement> placements, bool mirrored)
	{
		if (placements.empty())
			return;
		auto viewProjection = CurrentViewProjection();
		if (!viewProjection)
			return;
		auto placed = PlacedOf(placements);
		std::array<float, 4> sunDirection{0.0f, 0.0f, -1.0f, 0.0f};
		std::array<float, 4> sunColour{};
		if (auto sky = WorldSky())
		{
			auto sun = SunOf(*sky);
			sunDirection = {sun.direction.x, sun.direction.y, sun.direction.z, 0.0f};
			sunColour = {sun.intensity.x, sun.intensity.y, sun.intensity.z, 0.0f};
		}
		auto fog = FogConstants();
		auto eye = CurrentEye().value_or(std::array<float, 3>{});
		OnRenderThread([placed = std::move(placed), viewProjection = *viewProjection, sunDirection, sunColour, fog, eye, mirrored](IDirect3DDevice9& device) {
			{
				std::vector<IUnknown*> letGo;
				{
					std::scoped_lock lock(retiredMutex);
					letGo.swap(retired);
				}
				for (auto* object : letGo)
					object->Release();
			}
			auto& gpu = GpuNow();
			if (!MakeShared(gpu, device))
				return;
			auto& stats = StatsNow();
			++stats.passes;
			device.SetVertexDeclaration(gpu.declaration);
			device.SetVertexShaderConstantF(0, viewProjection.data(), 4);
			device.SetVertexShaderConstantF(7, sunDirection.data(), 1);
			device.SetVertexShaderConstantF(8, sunColour.data(), 1);
			device.SetPixelShaderConstantF(2, fog.data(), 3);
			device.SetPixelShaderConstantF(6, sunDirection.data(), 1);
			device.SetPixelShaderConstantF(7, sunColour.data(), 1);
			const float eyeAt[4] = {eye[0], eye[1], eye[2], 0.0f};
			device.SetPixelShaderConstantF(10, eyeAt, 1);
			// the sun's shadow, once the world's shaders have bound its atlas this frame
			{
				auto* atlas = static_cast<IDirect3DBaseTexture9*>(SunAtlasTexture());
				SunShadowFrame sun = CurrentSunShadow();
				bool shadowed = atlas && sun.constants[SunColourRegister][3] > 0.0f;
				sun.constants[SunColourRegister][3] = shadowed ? 1.0f : 0.0f;
				device.SetPixelShaderConstantF(SunFirstRegister, &sun.constants[0][0], SunRegisters);
				device.SetTexture(15, shadowed ? atlas : nullptr);
				device.SetSamplerState(15, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(15, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(15, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
				device.SetSamplerState(15, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				device.SetSamplerState(15, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				device.SetSamplerState(15, D3DSAMP_SRGBTEXTURE, FALSE);
			}
			device.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			device.SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			device.SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device.SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			device.SetRenderState(D3DRS_STENCILENABLE, FALSE);
			device.SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			device.SetRenderState(D3DRS_FOGENABLE, FALSE);
			// lit in linear space like VertexLitGeneric: sRGB base reads and writes, the rest read as they are
			device.SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
			for (DWORD sampler = 0; sampler < 4; ++sampler)
			{
				device.SetSamplerState(sampler, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
				device.SetSamplerState(sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
				device.SetSamplerState(sampler, D3DSAMP_SRGBTEXTURE, sampler == 0 ? TRUE : FALSE);
			}
			auto batches = Choose(gpu, device, placed, viewProjection, eye);
			if (!Upload(gpu, device))
				return;
			const Placed* placedNow = nullptr;
			for (const auto& batch : batches)
			{
				if (batch.placed != placedNow)
				{
					placedNow = batch.placed;
					device.SetVertexShaderConstantF(4, placedNow->rows.data(), 3);
					device.SetPixelShaderConstantF(8, placedNow->rows.data(), 2);
				}
				if (batch.tableLights > 0)
					device.SetVertexShaderConstantF(LightTableRegister, gpu.lightTables.data() + batch.tableFirst * LightTableFloats,
						static_cast<UINT>(batch.tableLights * LightTableFloats / 4));
				const auto& group = *batch.group;
				auto& model = *group.model;
				const auto& lod = model.lods[batch.lod];
				const auto& gpuMeshes = model.gpu[batch.lod];
				device.SetStreamSource(1, gpu.instances, batch.first * static_cast<UINT>(sizeof(Instance)), sizeof(Instance));
				device.SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1u);
				stats.instances += batch.count;
				stats.lods[std::min<std::size_t>(batch.lod, stats.lods.size() - 1)] += batch.count;
				for (std::size_t m = 0; m < lod.meshes.size() && m < gpuMeshes.size(); ++m)
				{
					const auto& mesh = lod.meshes[m];
					const auto& buffers = gpuMeshes[m];
					auto materialIndex = static_cast<std::size_t>(world::MaterialOf(lod, mesh, group.skin));
					const auto* material = materialIndex < model.materials.size() ? model.materials[materialIndex].get() : nullptr;
					if (!material || !material->base || !buffers.vertices || !buffers.indices || !MakeTexture(device, *material->base))
					{
						++stats.skipped;
						continue;
					}
					bool detail = material->detail && MakeTexture(device, *material->detail);
					bool bump = material->bump && MakeTexture(device, *material->bump);
					bool mask = material->selfIllumMask && MakeTexture(device, *material->selfIllumMask);
					// phong without a bump map lights a flat one
					bool phong = material->phong && (bump || MakeTexture(device, FlatNormal()));
					auto* normalTexture = bump ? material->bump->gpu : phong ? FlatNormal().gpu : nullptr;
					bool exponentTexture = phong && material->phongExponentTexture && MakeTexture(device, *material->phongExponentTexture);
					bump = bump || phong;
					unsigned variant = (detail ? DetailVariant : 0u) | (material->alphaTest ? AlphaTestVariant : 0u) |
						(material->unlit ? UnlitVariant : 0u) | (bump ? BumpVariant : 0u) | (material->selfIllum ? SelfIllumVariant : 0u) |
						(phong ? PhongVariant : 0u);
					auto* pixelShader = PixelShader(gpu, device, variant);
					if (!pixelShader)
					{
						++stats.skipped;
						continue;
					}
					device.SetVertexShader(gpu.vertexShaders[material->unlit ? 1 : bump ? 2 : 0]);
					device.SetPixelShader(pixelShader);
					const float halfLambert[4] = {material->halfLambert ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
					const float colour[4] = {material->color[0], material->color[1], material->color[2], 1.0f};
					const float detailAndAlpha[4] = {material->detailScale, material->detailBlend, material->alphaReference, halfLambert[0]};
					const float selfIllum[4] = {material->selfIllumTint[0], material->selfIllumTint[1], material->selfIllumTint[2], mask ? 1.0f : 0.0f};
					device.SetVertexShaderConstantF(9, halfLambert, 1);
					device.SetPixelShaderConstantF(0, colour, 1);
					device.SetPixelShaderConstantF(1, detailAndAlpha, 1);
					device.SetPixelShaderConstantF(5, selfIllum, 1);
					device.SetTexture(0, material->base->gpu);
					device.SetTexture(1, detail ? material->detail->gpu : nullptr);
					device.SetTexture(2, normalTexture);
					device.SetTexture(3, mask ? material->selfIllumMask->gpu : nullptr);
					if (phong)
					{
						const float phongTerms[4] = {exponentTexture ? material->phongExponent : std::max(material->phongExponent, 0.0f),
							material->phongBoost, material->phongBaseMask ? 1.0f : 0.0f, material->phongAlbedoTint && exponentTexture ? 1.0f : 0.0f};
						const float fresnel[4] = {material->phongFresnel[0], material->phongFresnel[1], material->phongFresnel[2], 0.0f};
						const float tint[4] = {material->phongTint[0], material->phongTint[1], material->phongTint[2], 0.0f};
						device.SetPixelShaderConstantF(11, phongTerms, 1);
						device.SetPixelShaderConstantF(12, fresnel, 1);
						device.SetPixelShaderConstantF(13, tint, 1);
						device.SetTexture(4, exponentTexture ? material->phongExponentTexture->gpu : nullptr);
					}
					// Source's models are wound clockwise from the front
					device.SetRenderState(D3DRS_CULLMODE, material->noCull ? D3DCULL_NONE : mirrored ? D3DCULL_CW : D3DCULL_CCW);
					device.SetStreamSource(0, buffers.vertices, 0, sizeof(world::StudioVertex));
					device.SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | batch.count);
					device.SetIndices(buffers.indices);
					device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, static_cast<UINT>(mesh.vertices.size()), 0,
						static_cast<UINT>(mesh.indices.size() / 3));
					++stats.draws;
				}
			}
			device.SetStreamSource(1, nullptr, 0, 0);
			if (stats.on && std::chrono::steady_clock::now() - stats.since > std::chrono::seconds(5))
			{
				double passes = static_cast<double>(std::max(stats.passes, 1ll));
				std::string lods;
				for (auto count : stats.lods)
					lods += std::format(" {:.0f}", count / passes);
				Log::Info("static prop stats: {:.1f} draws, {:.0f} props a pass (by LOD{}), {:.0f} out of view, {:.0f} faded out, {:.1f} meshes left out",
					stats.draws / passes, stats.instances / passes, lods, stats.culled / passes, stats.faded / passes, stats.skipped / passes);
				stats = {};
			}
		});
	}

	void ForgetStaticPropFiles()
	{
		auto& files = FilesNow();
		files.models.clear();
		files.materials.clear();
		files.textures.clear();
		files.failed.clear();
	}
}
