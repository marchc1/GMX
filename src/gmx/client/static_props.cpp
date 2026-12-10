#include "gmx/client/static_props.h"

#include "gmx/client/frame_profile.h"
#include "gmx/client/game_files.h"
#include "gmx/client/level_renderer.h"
#include "gmx/client/render_space.h"
#include "gmx/client/render_thread.h"
#include "gmx/engine/double_queries.h"
#include "gmx/log.h"
#include "gmx/platform/d3d9_device_patch.h"
#include "gmx/platform/process.h"
#include "gmx/world/generator.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/studio_model.h"
#include "gmx/world/vmt.h"
#include "gmx/world/vtf.h"

#include <windows.h>
#include <d3d9.h>
#include <d3dcommon.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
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
			/// $phong: highlights from the lamps, a pixel at a time, as a phong VertexLitGeneric has them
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

		/// A model drawn far off as a picture of it: LOD 0 seen from around it and above, its colour in one atlas and its
		/// normals in another, sRGB like the textures. Render thread
		struct Impostor
		{
			IDirect3DTexture9* albedo = nullptr;
			IDirect3DTexture9* normal = nullptr;
			/// Each view's part of its cell the model covers, from 0 to 1 across and down, for its quads to cover no more
			std::vector<std::array<float, 4>> covers;
			bool tried = false;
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
			/// The .vvd vertices its LODs draw, which baked vertex light covers
			std::size_t lightVertices = 0;
			/// Render thread, by skin
			std::map<int, Impostor> impostors;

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
				for (auto& [skin, impostor] : impostors)
				{
					Retire(impostor.albedo);
					Retire(impostor.normal);
				}
			}
		};

		/// A prop's place in its tile and the light it's in: 3 rows of a 3x4 matrix, then the light from +x, -x, +y,
		/// -y, +z and -z, then how faded in it is in the view, 1 solid, then its local lights as the shader finds them in
		/// the batch's table: from 1, -1 none, then where its baked vertex light starts in its props' light texture, -1
		/// none
		struct Instance
		{
			float rows[3][4];
			float cube[6][3];
			float fade = 1.0f;
			float lights[world::MaxLocalLights] = {-1.0f, -1.0f, -1.0f, -1.0f};
			float lightFirst = -1.0f;
		};
		static_assert(sizeof(Instance) == 144);

		/// A prop drawn as its impostor, from its root's anchor: the middle of its bounds and their radius, its rotation's
		/// rows each with a coordinate of its origin, its baked light (w 1 with some), its fade distances squared (the
		/// second negative for none) then the cube's -z green and blue, and the rest of the cube as Instance has it
		struct ImpostorInstance
		{
			float middle[4];
			float rows[3][4];
			float light[4];
			float fade[4];
			float cube[4][4];
		};
		static_assert(sizeof(ImpostorInstance) == 160);

		/// An impostor's views: all around the model, then up from level in steps of 90 / (Elevations - 1) degrees
		constexpr int ImpostorAzimuths = 8;
		constexpr int ImpostorElevations = 4;
		/// Texels a side of a view
		constexpr int ImpostorCell = 128;
		/// Down to views of 4 texels
		constexpr int ImpostorMips = 6;
		/// A prop smaller on screen than this many pixels across is drawn as its impostor, a view's cell being 128
		constexpr float ImpostorPixels = 120.0f;
		/// The water's reflection and refraction leave props out from this many times ImpostorPixels
		constexpr float WaterImpostorScale = 3.0f;

		/// Texels a row of a props' light texture, a power of two so the shader's divide is exact
		constexpr std::size_t LightTextureWidth = 4096;
		/// Rows at most
		constexpr std::size_t LightTextureHeight = 4096;

		/// IEEE half, rounded to nearest, past its range to its largest
		std::uint16_t Half(float value)
		{
			std::uint32_t bits;
			std::memcpy(&bits, &value, 4);
			std::uint16_t sign = static_cast<std::uint16_t>((bits >> 16) & 0x8000u);
			std::uint32_t magnitude = bits & 0x7FFFFFFFu;
			if (magnitude >= 0x7F800000u)
				return static_cast<std::uint16_t>(sign | (magnitude > 0x7F800000u ? 0x7E00u : 0x7BFFu));
			// 65504, the largest
			if (magnitude >= 0x477FF000u)
				return static_cast<std::uint16_t>(sign | 0x7BFFu);
			// under the smallest normal: denormals
			if (magnitude < 0x38800000u)
			{
				float scaled = std::fabs(value) * 16777216.0f;
				return static_cast<std::uint16_t>(sign | static_cast<std::uint16_t>(std::lround(scaled)));
			}
			std::uint32_t rounded = magnitude + 0x00000FFFu + ((magnitude >> 13) & 1u);
			return static_cast<std::uint16_t>(sign | ((rounded - 0x38000000u) >> 13));
		}

		/// A local light that isn't there
		constexpr int NoLight = -2;

		/// STATIC_PROP_FLAG_FADES's distances squared, as CStaticPropMgr keeps them. A negative maxSq never fades
		struct Fade
		{
			float minSq = 0.0f;
			float maxSq = -1.0f;
			float falloff = 0.0f;
		};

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
			/// Where each instance's light is looked up, in its tile: the middle of its bounds
			std::vector<math::Vector3d> lightAt;
			/// Each instance's bounds as a sphere: lightAt and a radius
			std::vector<float> radii;
			std::vector<Fade> fades;
			/// Each instance's local lights: indices into the props' lights or NoLight
			std::vector<std::array<int, world::MaxLocalLights>> locals;
			/// Each instance's baked vertex light over all its vertices, for its impostor. 0 without
			std::vector<math::Vector3f> meanLight;
			/// A sphere around all of them, in the tile
			math::Vector3d middle;
			float radius = 0.0f;
			/// The farthest any is seen at, squared, or -1 when one never fades
			float fadeSq = -1.0f;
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
			for (const auto& lod : model->lods)
			{
				for (const auto& mesh : lod.meshes)
				{
					for (const auto& vertex : mesh.vertices)
						model->lightVertices = std::max(model->lightVertices, static_cast<std::size_t>(vertex.lightIndex) + 1);
				}
			}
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

		// The vertex stage's constants and functions are left out of the pixel shaders: Wine's d3dcompiler puts a shader's
		// literals after the highest register any constant in the source names, used or not, past ps_3_0's c223
		constexpr const char* ShaderSource = R"(
#ifdef VERTEX_SHADER
float4 viewProjection[4] : register(c0);
// the placement: the tile's coordinates to the view's frame
float4 placement[3] : register(c4);
// x 1 for $halflambert
float4 vsHalfLambert : register(c9);
// the batch's lights, 4 each, in the view's frame: position and type (emittype_t), intensity and exponent, constant,
// linear and quadratic attenuation and stopdot, the way it points and stopdot2
float4 lightTable[192] : register(c10);
#ifdef VERTEXLIGHT
// the props' baked vertex light, a texel a vertex, rows of x texels; y 1 / x, z 1 / the height
sampler2D vertexLight : register(s0);
float4 vertexLightSize : register(c7);
#endif
#endif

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
	// slots in the table from 1, -1 none
	float4 lights : BLENDINDICES0;
	// the vertex's baked light: its number, and where the prop's start, -1 none
	float lightIndex : TEXCOORD8;
	float lightFirst : TEXCOORD9;
};

struct VsOut
{
	float4 position : POSITION;
	// uv, projected z as range fog takes it, the height
	float4 uvFog : TEXCOORD0;
	// the light, or with a bump map the lamps' light; w the fade
	float4 light : TEXCOORD1;
#ifdef BUMP
	// in the tile's axes; tangent.w the side the binormal is on
	float4 normal : TEXCOORD2;
	float4 tangent : TEXCOORD3;
	// where the lamps' light comes from, in the view's axes
	float3 lampDirection : TEXCOORD4;
	// the cube's 18 values in order, then where it is in x and y
	float4 cube[5] : TEXCOORD5;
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

#ifdef VERTEX_SHADER
// a local light's colour at a point without the facing term (Engine_WorldLightDistanceFalloff and Engine_WorldLightAngle),
// and the way to it
float3 Reaching(float slot, float3 world, out float3 toLight)
{
	toLight = float3(0, 0, 1);
	if (slot < 0.5)
		return float3(0, 0, 0);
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
	float3 light = float3(0, 0, 0);
	bool baked = false;
#ifdef VERTEXLIGHT
	// in place of the ambient light and the local lights, as VertexLitGeneric's STATIC_LIGHT_VERTEX
	baked = i.lightFirst >= 0;
	if (baked)
	{
		float texel = i.lightFirst + i.lightIndex;
		float row = floor(texel * vertexLightSize.y);
		float column = texel - row * vertexLightSize.x;
		light = tex2Dlod(vertexLight, float4((column + 0.5) * vertexLightSize.y, (row + 0.5) * vertexLightSize.z, 0, 0)).rgb;	}
#endif
	if (!baked)
	{
		float3 n2 = normal * normal;
		light = n2.x * (normal.x >= 0 ? i.cubeXPos : i.cubeXNeg) + n2.y * (normal.y >= 0 ? i.cubeYPos : i.cubeYNeg) +
			n2.z * (normal.z >= 0 ? i.cubeZPos : i.cubeZNeg);
		for (int k = 0; k < 4; ++k)
		{
			float3 toLight;
			light += Reaching(lights[k], world.xyz, toLight) * Facing(turned, toLight, vsHalfLambert.x);
		}
	}
#ifdef UNLIT
	light = float3(1, 1, 1);
#endif
	o.light = float4(light, i.fade);
#endif
	return o;
}
#endif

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
// the placement's first two rows, turning the tile's axes into the view's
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
float3 Fogged(float3 colour, float4 uvFog)
{
	float projectedZ = uvFog.z;
	float height = uvFog.w;
	if (fogColour.w > 0)
	{
		float underWater = saturate((fogParams.y - height) / (eyeAndScale.x - height));
		return lerp(colour, fogColour.rgb, saturate(underWater * projectedZ * fogParams.w));
	}
	float fog = saturate(min(fogParams.z, projectedZ * fogParams.w - fogParams.x));
	return lerp(colour, fogColour.rgb, fog * fog);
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
	float lampLength = length(i.lampDirection);
	if (lampLength > 0)
		light += i.light.rgb * Facing(turned, i.lampDirection / lampLength, detailAndAlpha.w);
#else
	float3 light = i.light.rgb;
#endif
	float3 colour = albedo.rgb * light;
#ifdef PHONG
	// SpecularAndRimTerms and the three-range Fresnel, for the lamps
	float3 position = float3(i.cube[4].zw, i.uvFog.w);
	float3 toEye = normalize(psEye.xyz - position);
	float3 reflected = reflect(-toEye, turned);
	float4 exponentTexel = tex2D(phongExponent, uv);
	float exponent = phongTerms.x >= 0 ? phongTerms.x : exponentTexel.r * 149.0 + 1.0;
	float3 specular = float3(0, 0, 0);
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
	return float4(Fogged(colour * eyeAndScale.y, i.uvFog), 1.0);
}

#ifdef VERTEX_SHADER
// impostors: the eye in the view's frame, and the side of the water drawn: x its height, y 1 for what reaches above it,
// -1 under, 0 all
float4 impostorEye : register(c202);
float4 impostorSide : register(c203);
// each view's part of its cell the model covers: left, top, right and bottom from 0 to 1
float4 impostorCovers[32] : register(c208);
// a capture's model to clip space, rows
float4 captureMatrix[4] : register(c204);
#endif

static const float Pi = 3.14159265;

struct ImpostorIn
{
	float2 corner : POSITION;
	float4 middle : TEXCOORD1;
	float4 row0 : TEXCOORD2;
	float4 row1 : TEXCOORD3;
	float4 row2 : TEXCOORD4;
	float4 light : TEXCOORD5;
	float4 fade : TEXCOORD6;
	float4 cube0 : TEXCOORD7;
	float4 cube1 : COLOR0;
	float4 cube2 : COLOR1;
	float4 cube3 : BLENDWEIGHT0;
};

struct ImpostorOut
{
	float4 position : POSITION;
	float4 uvFog : TEXCOORD0;
	// the baked light, w the fade
	float4 light : TEXCOORD1;
	// the model's axes to the view's, rows, w 1 with baked light
	float4 axes0 : TEXCOORD2;
	float3 axes1 : TEXCOORD3;
	float3 axes2 : TEXCOORD4;
	float4 cube[5] : TEXCOORD5;
};

#ifdef VERTEX_SHADER
float3 Turned(float3 v)
{
	return float3(dot(placement[0].xyz, v), dot(placement[1].xyz, v), dot(placement[2].xyz, v));
}

ImpostorOut ImpostorVs(ImpostorIn i)
{
	ImpostorOut o = (ImpostorOut)0;
	float3 middle = float3(dot(placement[0], float4(i.middle.xyz, 1.0)), dot(placement[1], float4(i.middle.xyz, 1.0)),
		dot(placement[2], float4(i.middle.xyz, 1.0)));
	float4 at = float4(i.row0.w, i.row1.w, i.row2.w, 1.0);
	float3 origin = float3(dot(placement[0], at), dot(placement[1], at), dot(placement[2], at));
	float radius = i.middle.w;
	// CStaticPropMgr::ComputePropOpacity's, by the origin
	float3 delta = origin - impostorEye.xyz;
	float distanceSq = dot(delta, delta);
	float alpha = 1.0;
	if (i.fade.y >= 0)
		alpha = distanceSq >= i.fade.y ? 0.0 : distanceSq <= i.fade.x ? 1.0 : saturate((i.fade.y - distanceSq) / (i.fade.y - i.fade.x));
	bool away = impostorSide.y > 0 ? middle.z + radius < impostorSide.x : impostorSide.y < 0 && middle.z - radius > impostorSide.x;
	if (alpha <= 0 || away)
	{
		// behind the far plane
		o.position = float4(0, 0, 2, 1);
		return o;
	}
	// the view nearest the way to the eye, in the model's axes
	float3 toEye = normalize(impostorEye.xyz - middle);
	float3 seen = toEye.x * i.row0.xyz + toEye.y * i.row1.xyz + toEye.z * i.row2.xyz;
	float step = 2.0 * Pi / 8.0;
	float column = fmod(floor(atan2(seen.y, seen.x) / step + 0.5) + 8.0, 8.0);
	float row = clamp(floor(asin(clamp(seen.z, -1.0, 1.0)) / (Pi / 6.0) + 0.5), 0.0, 3.0);
	float azimuth = column * step;
	float elevation = row * Pi / 6.0;
	float3 way = float3(cos(elevation) * cos(azimuth), cos(elevation) * sin(azimuth), sin(elevation));
	float3 up = float3(-sin(elevation) * cos(azimuth), -sin(elevation) * sin(azimuth), cos(elevation));
	float3 right = cross(up, way);
	float3 axes0 = Turned(float3(i.row0.x, i.row1.x, i.row2.x));
	float3 axes1 = Turned(float3(i.row0.y, i.row1.y, i.row2.y));
	float3 axes2 = Turned(float3(i.row0.z, i.row1.z, i.row2.z));
	// the model's axes are the columns
	float3 rightSeen = right.x * axes0 + right.y * axes1 + right.z * axes2;
	float3 upSeen = up.x * axes0 + up.y * axes1 + up.z * axes2;
	// the corner in the cell, trimmed to where the model is
	float4 cover = impostorCovers[(int)(row * 8.0 + column + 0.5)];
	float2 inCell = lerp(cover.xy, cover.zw, float2(0.5 + 0.5 * i.corner.x, 0.5 - 0.5 * i.corner.y));
	float3 corner = middle + ((2.0 * inCell.x - 1.0) * rightSeen + (1.0 - 2.0 * inCell.y) * upSeen) * radius;
	float4 world = float4(corner, 1.0);
	o.position = float4(dot(viewProjection[0], world), dot(viewProjection[1], world), dot(viewProjection[2], world), dot(viewProjection[3], world));
	float2 uv = float2((column + inCell.x) / 8.0, (row + inCell.y) / 4.0);
	o.uvFog = float4(uv, o.position.z, corner.z);
	o.light = float4(i.light.rgb, alpha);
	o.axes0 = float4(axes0.x, axes1.x, axes2.x, i.light.w);
	o.axes1 = float3(axes0.y, axes1.y, axes2.y);
	o.axes2 = float3(axes0.z, axes1.z, axes2.z);
	o.cube[0] = i.cube0;
	o.cube[1] = i.cube1;
	o.cube[2] = i.cube2;
	o.cube[3] = i.cube3;
	o.cube[4] = float4(i.fade.zw, 0, 0);
	return o;
}
#endif

sampler2D impostorAlbedo : register(s0);
sampler2D impostorNormal : register(s1);

float4 ImpostorPs(ImpostorOut i, float2 pixel : VPOS) : COLOR
{
	clip(i.light.w - Dither(pixel));
	float4 albedo = tex2D(impostorAlbedo, i.uvFog.xy);
	clip(albedo.a - 0.5);
	// a 1 where the model's material is unlit
	float4 packed = tex2D(impostorNormal, i.uvFog.xy);
	float3 n = packed.xyz * 2.0 - 1.0;
	float3 normal = normalize(float3(dot(i.axes0.xyz, n), dot(i.axes1, n), dot(i.axes2, n)));
	float3 cube[6] = {i.cube[0].xyz, float3(i.cube[0].w, i.cube[1].xy), float3(i.cube[1].zw, i.cube[2].x), i.cube[2].yzw, i.cube[3].xyz,
		float3(i.cube[3].w, i.cube[4].xy)};
	float3 n2 = normal * normal;
	float3 light = n2.x * (normal.x >= 0 ? cube[0] : cube[1]) + n2.y * (normal.y >= 0 ? cube[2] : cube[3]) +
		n2.z * (normal.z >= 0 ? cube[4] : cube[5]);
	// baked light shaped by the cube
	if (i.axes0.w > 0.5)
	{
		float3 mean = (cube[0] + cube[1] + cube[2] + cube[3] + cube[4] + cube[5]) / 6.0;
		light = i.light.rgb * min(light / max(mean, 0.0001), 2.0);
	}
	light = lerp(light, float3(1, 1, 1), saturate(packed.a));
	return float4(Fogged(albedo.rgb * light * eyeAndScale.y, i.uvFog), 1.0);
}

struct CaptureIn
{
	float3 position : POSITION;
	float3 normal : NORMAL;
	float2 uv : TEXCOORD0;
};

struct CaptureOut
{
	float4 position : POSITION;
	float2 uv : TEXCOORD0;
	float3 normal : TEXCOORD1;
};

#ifdef VERTEX_SHADER
CaptureOut CaptureVs(CaptureIn i)
{
	CaptureOut o;
	float4 p = float4(i.position, 1.0);
	o.position = float4(dot(captureMatrix[0], p), dot(captureMatrix[1], p), dot(captureMatrix[2], p), dot(captureMatrix[3], p));
	o.uv = i.uv;
	o.normal = i.normal;
	return o;
}
#endif

// x 1 for $alphatest, y 1 for unlit
float4 captureFlags : register(c14);
// the way the capture looks from, in the model's axes
float4 captureWay : register(c15);

struct CaptureTargets
{
	float4 albedo : COLOR0;
	float4 normal : COLOR1;
};

CaptureTargets CapturePs(CaptureOut i)
{
	CaptureTargets o;
	float4 albedo = tex2D(baseTexture, i.uv);
	if (captureFlags.x > 0.5)
		clip(albedo.a - detailAndAlpha.z);
	float3 normal = normalize(i.normal);
	// a face seen from behind, as a $nocull one is, is lit from the side it's seen from
	if (dot(normal, captureWay.xyz) < 0)
		normal = -normal;
	o.albedo = float4(albedo.rgb * modulation.rgb, 1.0);
	o.normal = float4(normal * 0.5 + 0.5, captureFlags.y);
	return o;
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

		/// Lit by baked vertex light where there is some: vertex shaders only
		constexpr unsigned VertexLightVariant = Variants;

		/// Lit, unlit, bumped, and lit by baked vertex light
		constexpr std::array<unsigned, 4> VertexVariants = {0u, UnlitVariant, BumpVariant, VertexLightVariant};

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
			/// Vertex shaders read A16B16G16R16F textures: baked vertex light is drawn
			bool vertexLight = false;
			std::array<IDirect3DPixelShader9*, Variants> pixelShaders{};
			std::array<bool, Variants> pixelTried{};
			/// The instances drawn in a pass, filled again each pass
			IDirect3DVertexBuffer9* instances = nullptr;
			std::size_t capacity = 0;
			std::vector<Instance> staged;
			/// The batches' light tables, LightTableFloats a light
			std::vector<float> lightTables;

			bool impostorsTried = false;
			bool impostorsFailed = true;
			IDirect3DVertexShader9* impostorVs = nullptr;
			IDirect3DPixelShader9* impostorPs = nullptr;
			IDirect3DVertexDeclaration9* impostorDeclaration = nullptr;
			/// A quad's corners, -1 to 1, and its two triangles
			IDirect3DVertexBuffer9* quad = nullptr;
			IDirect3DIndexBuffer9* quadIndices = nullptr;
			IDirect3DVertexShader9* captureVs = nullptr;
			IDirect3DPixelShader9* capturePs = nullptr;
			IDirect3DVertexDeclaration9* captureDeclaration = nullptr;
			/// What impostors are drawn into, and read back through
			IDirect3DTexture9* captureAlbedo = nullptr;
			IDirect3DTexture9* captureNormal = nullptr;
			IDirect3DSurface9* captureDepth = nullptr;
			IDirect3DSurface9* readAlbedo = nullptr;
			IDirect3DSurface9* readNormal = nullptr;
		};

		Gpu& GpuNow()
		{
			static Gpu gpu;
			return gpu;
		}

		/// With -gmx_prop_stats, on the render thread: draws, instances and meshes left out, logged every few seconds
		struct Stats
		{
			bool on = platform::HasLaunchOption("-gmx_prop_stats");
			std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
			long long passes = 0;
			long long draws = 0;
			long long instances = 0;
			long long culled = 0;
			long long faded = 0;
			long long skipped = 0;
			long long impostors = 0;
			long long impostorDraws = 0;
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
			if (variant & VertexLightVariant)
				macros.push_back({"VERTEXLIGHT", "1"});
			if (target[0] == 'v')
				macros.push_back({"VERTEX_SHADER", "1"});
			macros.push_back({nullptr, nullptr});
			static const std::string_view source = ShaderSource;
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
			IDirect3D9* d3d = nullptr;
			D3DDEVICE_CREATION_PARAMETERS creation{};
			D3DDISPLAYMODE mode{};
			if (SUCCEEDED(device.GetDirect3D(&d3d)) && SUCCEEDED(device.GetCreationParameters(&creation)) &&
				SUCCEEDED(device.GetDisplayMode(0, &mode)))
				gpu.vertexLight = SUCCEEDED(d3d->CheckDeviceFormat(creation.AdapterOrdinal, creation.DeviceType, mode.Format, D3DUSAGE_QUERY_VERTEXTEXTURE,
					D3DRTYPE_TEXTURE, D3DFMT_A16B16G16R16F));
			if (d3d)
				d3d->Release();
			if (!gpu.vertexLight)
				Log::Warning("static props: vertex shaders can't read baked vertex light here, the ambient light lights props instead");
			for (std::size_t v = 0; v < VertexVariants.size(); ++v)
			{
				if (VertexVariants[v] == VertexLightVariant && !gpu.vertexLight)
					continue;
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
				{0, 48, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 8},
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
				{1, 140, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 9},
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
			platform::DeviceMemoryTag tag("prop textures");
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
			platform::DeviceMemoryTag tag("prop meshes");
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

		bool MakeImpostorShared(Gpu& gpu, IDirect3DDevice9& device)
		{
			if (gpu.impostorsTried)
				return !gpu.impostorsFailed;
			gpu.impostorsTried = true;
			platform::DeviceMemoryTag tag("impostor capture");
			D3DCAPS9 caps{};
			if (FAILED(device.GetDeviceCaps(&caps)) || caps.NumSimultaneousRTs < 2)
			{
				Log::Warning("static props: the device can't draw into two targets at once, far props are drawn as models");
				return false;
			}
			auto vertexShader = [&](const char* entry, IDirect3DVertexShader9** out) {
				auto* code = Compile(gpu, entry, "vs_3_0", 0);
				if (!code)
					return false;
				bool made = SUCCEEDED(device.CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), out));
				code->Release();
				return made;
			};
			auto pixelShader = [&](const char* entry, IDirect3DPixelShader9** out) {
				auto* code = Compile(gpu, entry, "ps_3_0", 0);
				if (!code)
					return false;
				bool made = SUCCEEDED(device.CreatePixelShader(static_cast<const DWORD*>(code->GetBufferPointer()), out));
				code->Release();
				return made;
			};
			if (!vertexShader("ImpostorVs", &gpu.impostorVs) || !pixelShader("ImpostorPs", &gpu.impostorPs) ||
				!vertexShader("CaptureVs", &gpu.captureVs) || !pixelShader("CapturePs", &gpu.capturePs))
			{
				Log::Error("static props: the impostor shaders weren't made, far props are drawn as models");
				return false;
			}
			const D3DVERTEXELEMENT9 impostor[] = {
				{0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
				{1, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1},
				{1, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2},
				{1, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3},
				{1, 48, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4},
				{1, 64, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 5},
				{1, 80, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 6},
				{1, 96, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 7},
				{1, 112, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0},
				{1, 128, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1},
				{1, 144, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT, 0},
				D3DDECL_END(),
			};
			const D3DVERTEXELEMENT9 capture[] = {
				{0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
				{0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0},
				{0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
				D3DDECL_END(),
			};
			const float corners[] = {-1.0f, -1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f};
			const std::uint16_t triangles[] = {0, 1, 2, 0, 2, 3};
			gpu.quad = VertexBuffer(device, corners, sizeof(corners));
			gpu.quadIndices = Filled<IDirect3DIndexBuffer9>(device, triangles, sizeof(triangles), [](IDirect3DDevice9& d, UINT size, IDirect3DIndexBuffer9** out) {
				return d.CreateIndexBuffer(size, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, out, nullptr);
			});
			UINT width = ImpostorCell * ImpostorAzimuths, height = ImpostorCell * ImpostorElevations;
			if (FAILED(device.CreateVertexDeclaration(impostor, &gpu.impostorDeclaration)) ||
				FAILED(device.CreateVertexDeclaration(capture, &gpu.captureDeclaration)) || !gpu.quad || !gpu.quadIndices ||
				FAILED(device.CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gpu.captureAlbedo, nullptr)) ||
				FAILED(device.CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gpu.captureNormal, nullptr)) ||
				FAILED(device.CreateDepthStencilSurface(width, height, D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0, TRUE, &gpu.captureDepth, nullptr)) ||
				FAILED(device.CreateOffscreenPlainSurface(width, height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &gpu.readAlbedo, nullptr)) ||
				FAILED(device.CreateOffscreenPlainSurface(width, height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &gpu.readNormal, nullptr)))
			{
				Log::Error("static props: what impostors are made with wasn't made, far props are drawn as models");
				return false;
			}
			gpu.impostorsFailed = false;
			return true;
		}

		/// A8R8G8B8 texels
		using Atlas = std::vector<std::uint32_t>;

		std::uint32_t Channel(std::uint32_t texel, int shift)
		{
			return (texel >> shift) & 0xFFu;
		}

		/// The views' colours spread over the texels none covers, so filtering doesn't blend in black at their edges
		void Spread(Atlas& albedo, Atlas& normal, int width, int height)
		{
			std::vector<char> filled(albedo.size());
			for (std::size_t i = 0; i < albedo.size(); ++i)
				filled[i] = Channel(albedo[i], 24) >= 128;
			for (int pass = 0; pass < 4; ++pass)
			{
				auto next = filled;
				for (int y = 0; y < height; ++y)
				{
					for (int x = 0; x < width; ++x)
					{
						auto at = static_cast<std::size_t>(y) * width + x;
						if (filled[at])
							continue;
						std::uint32_t sums[2][3]{};
						std::uint32_t count = 0;
						for (auto [dx, dy] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}})
						{
							int nx = x + dx, ny = y + dy;
							// within the view
							if (nx < 0 || ny < 0 || nx >= width || ny >= height || nx / ImpostorCell != x / ImpostorCell || ny / ImpostorCell != y / ImpostorCell)
								continue;
							auto from = static_cast<std::size_t>(ny) * width + nx;
							if (!filled[from])
								continue;
							++count;
							for (int c = 0; c < 3; ++c)
							{
								sums[0][c] += Channel(albedo[from], 16 - 8 * c);
								sums[1][c] += Channel(normal[from], 16 - 8 * c);
							}
						}
						if (count == 0)
							continue;
						auto mix = [&](std::uint32_t texel, const std::uint32_t (&sum)[3]) {
							return (texel & 0xFF000000u) | ((sum[0] / count) << 16) | ((sum[1] / count) << 8) | (sum[2] / count);
						};
						albedo[at] = mix(albedo[at], sums[0]);
						normal[at] = mix(normal[at], sums[1]);
						next[at] = 1;
					}
				}
				filled = std::move(next);
			}
		}

		/// Half the size, each texel the mean of the four it covers
		Atlas Halved(const Atlas& from, int width, int height)
		{
			int w = width / 2, h = height / 2;
			Atlas out(static_cast<std::size_t>(w) * h);
			for (int y = 0; y < h; ++y)
			{
				for (int x = 0; x < w; ++x)
				{
					std::uint32_t texel = 0;
					for (int shift = 0; shift < 32; shift += 8)
					{
						std::uint32_t sum = 0;
						for (int k = 0; k < 4; ++k)
							sum += Channel(from[static_cast<std::size_t>(2 * y + k / 2) * width + 2 * x + k % 2], shift);
						texel |= ((sum + 2) / 4) << shift;
					}
					out[static_cast<std::size_t>(y) * w + x] = texel;
				}
			}
			return out;
		}

		/// Each view's alpha scaled to cover as much over half as it did at full size
		void KeepCoverage(Atlas& mip, int width, const std::vector<double>& covered, int cell)
		{
			int height = static_cast<int>(mip.size()) / width;
			for (int view = 0; view < ImpostorAzimuths * ImpostorElevations; ++view)
			{
				int x0 = (view % ImpostorAzimuths) * cell, y0 = (view / ImpostorAzimuths) * cell;
				if (y0 >= height)
					continue;
				auto coverage = [&](double scale) {
					int over = 0;
					for (int y = y0; y < y0 + cell; ++y)
						for (int x = x0; x < x0 + cell; ++x)
							over += Channel(mip[static_cast<std::size_t>(y) * width + x], 24) * scale >= 127.5;
					return static_cast<double>(over) / (cell * cell);
				};
				double low = 0.0, high = 8.0;
				for (int step = 0; step < 16; ++step)
				{
					double middle = (low + high) * 0.5;
					(coverage(middle) < covered[static_cast<std::size_t>(view)] ? low : high) = middle;
				}
				for (int y = y0; y < y0 + cell; ++y)
				{
					for (int x = x0; x < x0 + cell; ++x)
					{
						auto& texel = mip[static_cast<std::size_t>(y) * width + x];
						auto alpha = std::min(255u, static_cast<std::uint32_t>(std::lround(Channel(texel, 24) * high)));
						texel = (texel & 0x00FFFFFFu) | (alpha << 24);
					}
				}
			}
		}

		/// A default pool texture with these mips, through a system memory copy
		IDirect3DTexture9* AtlasTexture(IDirect3DDevice9& device, const std::vector<Atlas>& mips, int width, int height)
		{
			auto levels = static_cast<UINT>(mips.size());
			IDirect3DTexture9* staging = nullptr;
			if (FAILED(device.CreateTexture(static_cast<UINT>(width), static_cast<UINT>(height), levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &staging,
					nullptr)))
				return nullptr;
			for (UINT level = 0; level < levels; ++level)
			{
				D3DLOCKED_RECT rect{};
				if (FAILED(staging->LockRect(level, &rect, nullptr, 0)))
				{
					staging->Release();
					return nullptr;
				}
				int w = width >> level, h = height >> level;
				for (int y = 0; y < h; ++y)
					std::memcpy(static_cast<std::uint8_t*>(rect.pBits) + static_cast<std::size_t>(y) * static_cast<std::size_t>(rect.Pitch),
						mips[level].data() + static_cast<std::size_t>(y) * w, static_cast<std::size_t>(w) * 4);
				staging->UnlockRect(level);
			}
			IDirect3DTexture9* texture = nullptr;
			if (FAILED(device.CreateTexture(static_cast<UINT>(width), static_cast<UINT>(height), levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &texture,
					nullptr)) ||
				FAILED(device.UpdateTexture(staging, texture)))
			{
				if (texture)
					texture->Release();
				texture = nullptr;
			}
			staging->Release();
			return texture;
		}

		std::optional<Atlas> ReadBack(IDirect3DSurface9* surface, int width, int height)
		{
			D3DLOCKED_RECT rect{};
			if (FAILED(surface->LockRect(&rect, nullptr, D3DLOCK_READONLY)))
				return std::nullopt;
			Atlas out(static_cast<std::size_t>(width) * height);
			for (int y = 0; y < height; ++y)
				std::memcpy(out.data() + static_cast<std::size_t>(y) * width,
					static_cast<const std::uint8_t*>(rect.pBits) + static_cast<std::size_t>(y) * static_cast<std::size_t>(rect.Pitch),
					static_cast<std::size_t>(width) * 4);
			surface->UnlockRect();
			return out;
		}

		/// The model's impostor for a skin, made the first time it's asked for. Render thread
		bool MakeImpostor(Gpu& gpu, IDirect3DDevice9& device, Model& model, int skin)
		{
			auto& impostor = model.impostors[skin];
			if (impostor.tried)
				return impostor.albedo != nullptr;
			impostor.tried = true;
			platform::DeviceMemoryTag tag("impostors");
			if (!MakeImpostorShared(gpu, device) || !MakeModel(device, model) || model.gpu.empty())
				return false;
			const auto& lod = model.lods.front();
			const auto& buffers = model.gpu.front();
			auto middle = (lod.bounds.min + lod.bounds.max) * 0.5;
			double radius = math::Length(lod.bounds.max - lod.bounds.min) * 0.5;
			if (!(radius > 0.0))
				return false;
			int width = ImpostorCell * ImpostorAzimuths, height = ImpostorCell * ImpostorElevations;

			IDirect3DSurface9* oldTargets[2]{};
			IDirect3DSurface9* oldDepth = nullptr;
			D3DVIEWPORT9 oldViewport{};
			RECT oldScissor{};
			device.GetRenderTarget(0, &oldTargets[0]);
			device.GetRenderTarget(1, &oldTargets[1]);
			device.GetDepthStencilSurface(&oldDepth);
			device.GetViewport(&oldViewport);
			device.GetScissorRect(&oldScissor);
			IDirect3DSurface9* albedoTarget = nullptr;
			IDirect3DSurface9* normalTarget = nullptr;
			gpu.captureAlbedo->GetSurfaceLevel(0, &albedoTarget);
			gpu.captureNormal->GetSurfaceLevel(0, &normalTarget);
			device.SetRenderTarget(0, albedoTarget);
			device.SetRenderTarget(1, normalTarget);
			device.SetDepthStencilSurface(gpu.captureDepth);
			D3DVIEWPORT9 whole{0, 0, static_cast<DWORD>(width), static_cast<DWORD>(height), 0.0f, 1.0f};
			device.SetViewport(&whole);
			device.Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
			device.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			device.SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			device.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			device.SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device.SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			device.SetRenderState(D3DRS_STENCILENABLE, FALSE);
			device.SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			device.SetRenderState(D3DRS_FOGENABLE, FALSE);
			// a water view's clip plane, which shaders apply in clip space
			device.SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
			device.SetRenderState(D3DRS_DEPTHBIAS, 0);
			device.SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS, 0);
			device.SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
			device.SetRenderState(D3DRS_COLORWRITEENABLE1, 0xf);
			device.SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
			device.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
			device.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
			device.SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE);
			device.SetVertexDeclaration(gpu.captureDeclaration);
			device.SetVertexShader(gpu.captureVs);
			device.SetPixelShader(gpu.capturePs);
			device.SetStreamSource(1, nullptr, 0, 0);
			device.SetStreamSourceFreq(0, 1);
			device.SetStreamSourceFreq(1, 1);
			for (int row = 0; row < ImpostorElevations; ++row)
			{
				for (int column = 0; column < ImpostorAzimuths; ++column)
				{
					double azimuth = column * 2.0 * std::numbers::pi / ImpostorAzimuths;
					double elevation = row * 0.5 * std::numbers::pi / (ImpostorElevations - 1);
					math::Vector3d way{std::cos(elevation) * std::cos(azimuth), std::cos(elevation) * std::sin(azimuth), std::sin(elevation)};
					math::Vector3d up{-std::sin(elevation) * std::cos(azimuth), -std::sin(elevation) * std::sin(azimuth), std::cos(elevation)};
					auto right = math::Cross(up, way);
					// x and y across the bounds' sphere, z from its near side to its far side
					const float matrix[16] = {static_cast<float>(right.x / radius), static_cast<float>(right.y / radius), static_cast<float>(right.z / radius),
						static_cast<float>(-math::Dot(right, middle) / radius), static_cast<float>(up.x / radius), static_cast<float>(up.y / radius),
						static_cast<float>(up.z / radius), static_cast<float>(-math::Dot(up, middle) / radius), static_cast<float>(-way.x / (2.0 * radius)),
						static_cast<float>(-way.y / (2.0 * radius)), static_cast<float>(-way.z / (2.0 * radius)),
						static_cast<float>(0.5 + math::Dot(way, middle) / (2.0 * radius)), 0.0f, 0.0f, 0.0f, 1.0f};
					const float seenFrom[4] = {static_cast<float>(way.x), static_cast<float>(way.y), static_cast<float>(way.z), 0.0f};
					D3DVIEWPORT9 view{static_cast<DWORD>(column * ImpostorCell), static_cast<DWORD>(row * ImpostorCell), ImpostorCell, ImpostorCell, 0.0f, 1.0f};
					device.SetViewport(&view);
					device.SetVertexShaderConstantF(204, matrix, 4);
					device.SetPixelShaderConstantF(15, seenFrom, 1);
					for (std::size_t m = 0; m < lod.meshes.size() && m < buffers.size(); ++m)
					{
						const auto& mesh = lod.meshes[m];
						auto materialIndex = static_cast<std::size_t>(world::MaterialOf(lod, mesh, skin));
						const auto* material = materialIndex < model.materials.size() ? model.materials[materialIndex].get() : nullptr;
						if (!material || !material->base || !buffers[m].vertices || !buffers[m].indices || !MakeTexture(device, *material->base))
							continue;
						const float colour[4] = {material->color[0], material->color[1], material->color[2], 1.0f};
						const float alpha[4] = {0.0f, 0.0f, material->alphaReference, 0.0f};
						const float flags[4] = {material->alphaTest && !material->selfIllum ? 1.0f : 0.0f, material->unlit ? 1.0f : 0.0f, 0.0f, 0.0f};
						device.SetPixelShaderConstantF(0, colour, 1);
						device.SetPixelShaderConstantF(1, alpha, 1);
						device.SetPixelShaderConstantF(14, flags, 1);
						device.SetTexture(0, material->base->gpu);
						device.SetStreamSource(0, buffers[m].vertices, 0, sizeof(world::StudioVertex));
						device.SetIndices(buffers[m].indices);
						device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, static_cast<UINT>(mesh.vertices.size()), 0,
							static_cast<UINT>(mesh.indices.size() / 3));
					}
				}
			}
			device.SetRenderTarget(0, oldTargets[0]);
			device.SetRenderTarget(1, oldTargets[1]);
			device.SetDepthStencilSurface(oldDepth);
			device.SetViewport(&oldViewport);
			device.SetScissorRect(&oldScissor);
			for (auto* surface : {oldTargets[0], oldTargets[1], oldDepth})
			{
				if (surface)
					surface->Release();
			}
			bool read = SUCCEEDED(device.GetRenderTargetData(albedoTarget, gpu.readAlbedo)) &&
				SUCCEEDED(device.GetRenderTargetData(normalTarget, gpu.readNormal));
			albedoTarget->Release();
			normalTarget->Release();
			auto albedo = read ? ReadBack(gpu.readAlbedo, width, height) : std::nullopt;
			auto normal = read ? ReadBack(gpu.readNormal, width, height) : std::nullopt;
			if (!albedo || !normal)
				return false;

			// each view's covered texels' bounds, a texel wider each way for filtering
			impostor.covers.assign(ImpostorAzimuths * ImpostorElevations, {0.0f, 0.0f, 0.0f, 0.0f});
			for (int view = 0; view < ImpostorAzimuths * ImpostorElevations; ++view)
			{
				int x0 = (view % ImpostorAzimuths) * ImpostorCell, y0 = (view / ImpostorAzimuths) * ImpostorCell;
				int left = ImpostorCell, top = ImpostorCell, right = -1, bottom = -1;
				for (int y = 0; y < ImpostorCell; ++y)
				{
					for (int x = 0; x < ImpostorCell; ++x)
					{
						if (Channel((*albedo)[static_cast<std::size_t>(y0 + y) * width + x0 + x], 24) < 128)
							continue;
						left = std::min(left, x);
						right = std::max(right, x);
						top = std::min(top, y);
						bottom = std::max(bottom, y);
					}
				}
				if (right < 0)
					continue;
				auto edge = [](int texel) { return std::clamp(static_cast<float>(texel) / ImpostorCell, 0.0f, 1.0f); };
				impostor.covers[static_cast<std::size_t>(view)] = {edge(left - 1), edge(top - 1), edge(right + 2), edge(bottom + 2)};
			}
			Spread(*albedo, *normal, width, height);
			std::vector<double> covered(ImpostorAzimuths * ImpostorElevations);
			for (int view = 0; view < ImpostorAzimuths * ImpostorElevations; ++view)
			{
				int x0 = (view % ImpostorAzimuths) * ImpostorCell, y0 = (view / ImpostorAzimuths) * ImpostorCell, over = 0;
				for (int y = y0; y < y0 + ImpostorCell; ++y)
					for (int x = x0; x < x0 + ImpostorCell; ++x)
						over += Channel((*albedo)[static_cast<std::size_t>(y) * width + x], 24) >= 128;
				covered[static_cast<std::size_t>(view)] = static_cast<double>(over) / (ImpostorCell * ImpostorCell);
			}
			std::vector<Atlas> albedoMips{std::move(*albedo)}, normalMips{std::move(*normal)};
			for (int level = 1; level < ImpostorMips; ++level)
			{
				int w = width >> (level - 1), h = height >> (level - 1);
				albedoMips.push_back(Halved(albedoMips.back(), w, h));
				normalMips.push_back(Halved(normalMips.back(), w, h));
				KeepCoverage(albedoMips.back(), w / 2, covered, ImpostorCell >> level);
			}
			impostor.albedo = AtlasTexture(device, albedoMips, width, height);
			impostor.normal = AtlasTexture(device, normalMips, width, height);
			if (!impostor.albedo || !impostor.normal)
			{
				Retire(impostor.albedo);
				Retire(impostor.normal);
				impostor = {.tried = true};
				return false;
			}
			return true;
		}
	}

	class StaticProps
	{
	public:
		~StaticProps()
		{
			Retire(lightTexture);
		}

		std::vector<Group> groups;
		/// The map's lights, which the groups' locals index
		std::vector<world::ModelLight> lights;
		/// The instances' baked vertex light, A16B16G16R16F, LightTextureWidth texels a row
		std::vector<std::uint16_t> lightTexels;
		/// Render thread
		mutable IDirect3DTexture9* lightTexture = nullptr;
		mutable bool lightMade = false;
	};

	class PropField
	{
	public:
		~PropField()
		{
			for (auto& root : roots)
			{
				for (auto* buffer : root.gpu)
					Retire(buffer);
			}
		}

		/// A model with a skin: what one impostor shows
		struct Kind
		{
			std::shared_ptr<Model> model;
			int skin = 0;
		};

		/// A node's props of a kind: where they are in its root's buffer for the kind, the largest's radius, and the farthest
		/// any is seen at, squared, -1 when one never fades
		struct Range
		{
			std::uint32_t kind = 0;
			std::uint32_t first = 0;
			std::uint32_t count = 0;
			float radius = 0.0f;
			float fadeSq = -1.0f;
		};

		/// A square of 2^level tiles a side, down to one tile
		struct Node
		{
			/// In the world, around its props' bounds and origins
			math::Vector3d min;
			math::Vector3d max;
			std::array<std::int32_t, 4> children{-1, -1, -1, -1};
			std::vector<Range> ranges;
			/// A tile's placements
			std::vector<std::uint32_t> placements;
			bool leaf = false;
			std::uint32_t root = 0;
		};

		/// A square of FieldRootLevels levels, its props in floats from its anchor, a buffer of them for each kind in the
		/// order of its tiles' Morton codes, so every node's are in one run
		struct Root
		{
			math::Vector3d anchor;
			std::int32_t node = -1;
			/// By kind, until they're on the GPU
			mutable std::vector<std::vector<ImpostorInstance>> instances;
			/// Render thread
			mutable std::vector<IDirect3DVertexBuffer9*> gpu;
			mutable bool made = false;
		};

		std::vector<PropPlacement> placements;
		/// By placement, its groups' kinds
		std::vector<std::vector<std::uint32_t>> kindsOf;
		std::vector<Kind> kinds;
		std::vector<Node> nodes;
		std::vector<Root> roots;
	};

	namespace
	{
		/// 64 tiles a side
		constexpr int FieldRootLevels = 6;

		std::uint32_t Morton(std::uint32_t x, std::uint32_t y)
		{
			std::uint32_t code = 0;
			for (int bit = 0; bit < FieldRootLevels; ++bit)
				code |= (((x >> bit) & 1u) << (2 * bit)) | (((y >> bit) & 1u) << (2 * bit + 1));
			return code;
		}

		std::int64_t FloorDivide(std::int64_t a, std::int64_t b)
		{
			return a >= 0 ? a / b : -((-a + b - 1) / b);
		}

		void Grow(math::Vector3d& min, math::Vector3d& max, const math::Vector3d& point, double radius)
		{
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				min[axis] = std::min(min[axis], point[axis] - radius);
				max[axis] = std::max(max[axis], point[axis] + radius);
			}
		}

		/// A group's prop as its impostor draws it, from its root's anchor. Its cube's faces turn with the placement
		ImpostorInstance ImpostorOf(const PropPlacement& placement, const Group& group, std::size_t i, const math::Vector3d& anchor)
		{
			int turns = ((placement.quarterTurns % 4) + 4) % 4;
			double c = turns == 0 ? 1.0 : turns == 2 ? -1.0 : 0.0;
			double s = turns == 1 ? 1.0 : turns == 3 ? -1.0 : 0.0;
			auto place = [&](double x, double y, double z) { return math::Vector3d{c * x - s * y, s * x + c * y, z} + placement.origin - anchor; };
			ImpostorInstance out{};
			const auto& at = group.lightAt[i];
			auto middle = place(at.x, at.y, at.z);
			out.middle[0] = static_cast<float>(middle.x);
			out.middle[1] = static_cast<float>(middle.y);
			out.middle[2] = static_cast<float>(middle.z);
			out.middle[3] = group.radii[i];
			const auto& instance = group.instances[i];
			const auto& rows = instance.rows;
			double scale = std::sqrt(rows[0][0] * rows[0][0] + rows[1][0] * rows[1][0] + rows[2][0] * rows[2][0]);
			if (!(scale > 0.0))
				scale = 1.0;
			auto origin = place(rows[0][3], rows[1][3], rows[2][3]);
			for (std::size_t k = 0; k < 3; ++k)
			{
				// the model's axis k, turned
				double ax = rows[0][k] / scale, ay = rows[1][k] / scale, az = rows[2][k] / scale;
				out.rows[0][k] = static_cast<float>(c * ax - s * ay);
				out.rows[1][k] = static_cast<float>(s * ax + c * ay);
				out.rows[2][k] = static_cast<float>(az);
			}
			out.rows[0][3] = static_cast<float>(origin.x);
			out.rows[1][3] = static_cast<float>(origin.y);
			out.rows[2][3] = static_cast<float>(origin.z);
			const auto& light = group.meanLight[i];
			out.light[0] = light.x;
			out.light[1] = light.y;
			out.light[2] = light.z;
			out.light[3] = instance.lightFirst >= 0.0f ? 1.0f : 0.0f;
			out.fade[0] = group.fades[i].minSq;
			out.fade[1] = group.fades[i].maxSq;
			// +x, -x, +y and -y each go where the turn takes their way
			std::array<std::array<float, 3>, 6> faces{};
			const int ways[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
			for (std::size_t face = 0; face < 6; ++face)
			{
				std::size_t to = face;
				if (face < 4)
				{
					int x = static_cast<int>(c) * ways[face][0] - static_cast<int>(s) * ways[face][1];
					int y = static_cast<int>(s) * ways[face][0] + static_cast<int>(c) * ways[face][1];
					to = x == 1 ? 0 : x == -1 ? 1 : y == 1 ? 2 : 3;
				}
				faces[to] = {instance.cube[face][0], instance.cube[face][1], instance.cube[face][2]};
			}
			float values[18];
			for (std::size_t k = 0; k < 18; ++k)
				values[k] = faces[k / 3][k % 3];
			for (std::size_t k = 0; k < 16; ++k)
				out.cube[k / 4][k % 4] = values[k];
			out.fade[2] = values[16];
			out.fade[3] = values[17];
			return out;
		}

		struct FieldTile
		{
			std::uint32_t morton = 0;
			std::vector<std::uint32_t> placements;
		};

		/// The node over a root's tiles at a level, sorted by their Morton codes. A tile's props go into the root's buffers
		/// as it's reached, so the nodes' runs follow the codes
		std::int32_t BuildNode(PropField& field, std::uint32_t rootIndex, int level, std::span<const FieldTile> tiles)
		{
			auto index = static_cast<std::int32_t>(field.nodes.size());
			field.nodes.emplace_back();
			constexpr double Huge = std::numeric_limits<double>::max();
			math::Vector3d min{Huge, Huge, Huge}, max{-Huge, -Huge, -Huge};
			std::map<std::uint32_t, PropField::Range> ranges;
			std::array<std::int32_t, 4> children{-1, -1, -1, -1};
			if (level == 0)
			{
				auto& root = field.roots[rootIndex];
				for (auto p : tiles.front().placements)
				{
					const auto& placement = field.placements[p];
					const auto& groups = placement.props->groups;
					for (std::size_t g = 0; g < groups.size(); ++g)
					{
						const auto& group = groups[g];
						auto kind = field.kindsOf[p][g];
						auto& list = root.instances[kind];
						auto& range = ranges.try_emplace(kind, PropField::Range{kind, static_cast<std::uint32_t>(list.size()), 0, 0.0f, 0.0f}).first->second;
						for (std::size_t i = 0; i < group.instances.size(); ++i)
						{
							auto made = ImpostorOf(placement, group, i, root.anchor);
							list.push_back(made);
							Grow(min, max, root.anchor + math::Vector3d{made.middle[0], made.middle[1], made.middle[2]}, made.middle[3]);
							Grow(min, max, root.anchor + math::Vector3d{made.rows[0][3], made.rows[1][3], made.rows[2][3]}, 0.0);
							range.radius = std::max(range.radius, made.middle[3]);
							float fade = group.fades[i].maxSq;
							range.fadeSq = fade < 0.0f || range.fadeSq < 0.0f ? -1.0f : std::max(range.fadeSq, fade);
						}
						range.count = static_cast<std::uint32_t>(list.size()) - range.first;
					}
				}
			}
			else
			{
				std::size_t begin = 0;
				for (std::uint32_t quadrant = 0; quadrant < 4; ++quadrant)
				{
					auto end = begin;
					while (end < tiles.size() && ((tiles[end].morton >> (2 * (level - 1))) & 3u) == quadrant)
						++end;
					if (end > begin)
						children[quadrant] = BuildNode(field, rootIndex, level - 1, tiles.subspan(begin, end - begin));
					begin = end;
				}
				for (auto child : children)
				{
					if (child < 0)
						continue;
					const auto& node = field.nodes[static_cast<std::size_t>(child)];
					Grow(min, max, node.min, 0.0);
					Grow(min, max, node.max, 0.0);
					for (const auto& range : node.ranges)
					{
						auto [found, added] = ranges.try_emplace(range.kind, range);
						if (added)
							continue;
						auto& merged = found->second;
						auto end = std::max(merged.first + merged.count, range.first + range.count);
						merged.first = std::min(merged.first, range.first);
						merged.count = end - merged.first;
						merged.radius = std::max(merged.radius, range.radius);
						merged.fadeSq = merged.fadeSq < 0.0f || range.fadeSq < 0.0f ? -1.0f : std::max(merged.fadeSq, range.fadeSq);
					}
				}
			}
			auto& node = field.nodes[static_cast<std::size_t>(index)];
			node.min = min;
			node.max = max;
			node.children = children;
			node.leaf = level == 0;
			node.root = rootIndex;
			if (node.leaf)
				node.placements = tiles.front().placements;
			for (const auto& [kind, range] : ranges)
				node.ranges.push_back(range);
			return index;
		}
	}

	namespace
	{
		/// A placement's props, and the move from its coordinates to the view's frame as 3 rows
		struct Placed
		{
			std::shared_ptr<const StaticProps> props;
			std::array<float, 12> rows;
			/// By group, those drawn as impostors instead. Empty for none
			std::vector<char> skip;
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

		/// The props' light texture, made the first time they're drawn. Null without baked vertex light. Render thread
		IDirect3DTexture9* LightTexture(IDirect3DDevice9& device, const StaticProps& props)
		{
			if (props.lightMade)
				return props.lightTexture;
			props.lightMade = true;
			platform::DeviceMemoryTag tag("prop light");
			auto texels = props.lightTexels.size() / 4;
			if (texels == 0)
				return nullptr;
			auto height = static_cast<UINT>((texels + LightTextureWidth - 1) / LightTextureWidth);
			IDirect3DTexture9* staging = nullptr;
			if (FAILED(device.CreateTexture(static_cast<UINT>(LightTextureWidth), height, 1, 0, D3DFMT_A16B16G16R16F, D3DPOOL_SYSTEMMEM, &staging,
					nullptr)))
				return nullptr;
			D3DLOCKED_RECT rect{};
			if (FAILED(staging->LockRect(0, &rect, nullptr, 0)))
			{
				staging->Release();
				return nullptr;
			}
			std::size_t rowBytes = LightTextureWidth * 8;
			for (UINT row = 0; row < height; ++row)
			{
				auto* to = static_cast<std::uint8_t*>(rect.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(rect.Pitch);
				auto first = static_cast<std::size_t>(row) * LightTextureWidth * 4;
				auto count = std::min(LightTextureWidth * 4, props.lightTexels.size() - first);
				std::memset(to, 0, rowBytes);
				std::memcpy(to, props.lightTexels.data() + first, count * 2);
			}
			staging->UnlockRect(0);
			IDirect3DTexture9* texture = nullptr;
			if (SUCCEEDED(device.CreateTexture(static_cast<UINT>(LightTextureWidth), height, 1, 0, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &texture,
					nullptr)) &&
				SUCCEEDED(device.UpdateTexture(staging, texture)))
				props.lightTexture = texture;
			else if (texture)
				texture->Release();
			staging->Release();
			return props.lightTexture;
		}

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

		/// What the view sees: its planes, in the frame, and how many pixels across a unit is at a w of 1
		struct Seen
		{
			std::array<std::array<float, 4>, 6> planes{};
			/// A point's depth (its w)
			std::array<float, 4> depth{};
			float pixelsAtOne = 0.0f;
		};

		Seen SeenBy(IDirect3DDevice9& device, const std::array<float, 16>& m)
		{
			Seen seen;
			D3DVIEWPORT9 viewport{};
			device.GetViewport(&viewport);
			// ComputePixelWidthOfSphere(origin, 0.5) is this over the origin's w
			seen.pixelsAtOne = static_cast<float>(viewport.Height) * std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
			// left, right, bottom, top, near and far, from the rows
			auto& planes = seen.planes;
			for (std::size_t k = 0; k < 4; ++k)
			{
				planes[0][k] = m[12 + k] + m[k];
				planes[1][k] = m[12 + k] - m[k];
				planes[2][k] = m[12 + k] + m[4 + k];
				planes[3][k] = m[12 + k] - m[4 + k];
				planes[4][k] = m[8 + k];
				planes[5][k] = m[12 + k] - m[8 + k];
				seen.depth[k] = m[12 + k];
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
			return seen;
		}

		bool SphereInView(const Seen& seen, const std::array<float, 3>& middle, float radius)
		{
			for (const auto& p : seen.planes)
			{
				if (p[0] * middle[0] + p[1] * middle[1] + p[2] * middle[2] + p[3] < -radius)
					return false;
			}
			return true;
		}

		/// Whether a sphere is wholly on the side of the water the view leaves out
		bool PastWater(const std::optional<WaterSide>& side, float z, float radius)
		{
			return side && (side->above ? z + radius < side->height : z - radius > side->height);
		}

		/// The props in view into gpu.staged, each at the LOD the engine would draw it at, and their lights into
		/// gpu.lightTables, a new batch when a table is full. Render thread
		std::vector<Batch> Choose(Gpu& gpu, IDirect3DDevice9& device, const std::vector<Placed>& placed, const Seen& seen,
			const std::array<float, 16>& m, const std::array<float, 3>& eye, const std::optional<WaterSide>& side)
		{
			auto& stats = StatsNow();
			gpu.staged.clear();
			gpu.lightTables.clear();
			std::vector<Batch> batches;
			float pixelsAtOne = seen.pixelsAtOne;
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
				const auto& groups = place.props->groups;
				for (std::size_t g = 0; g < groups.size(); ++g)
				{
					const auto& group = groups[g];
					if (!place.skip.empty() && place.skip[g])
						continue;
					// all of them out of view, faded out or past the water
					auto all = toView(group.middle.x, group.middle.y, group.middle.z);
					float ax = all[0] - eye[0], ay = all[1] - eye[1], az = all[2] - eye[2];
					float nearest = std::max(std::sqrt(ax * ax + ay * ay + az * az) - group.radius, 0.0f);
					if (!SphereInView(seen, all, group.radius) || (group.fadeSq >= 0.0f && nearest * nearest >= group.fadeSq) ||
						PastWater(side, all[2], group.radius))
					{
						stats.culled += static_cast<long long>(group.instances.size());
						continue;
					}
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
						if (!SphereInView(seen, middle, group.radii[i]) || PastWater(side, middle[2], group.radii[i]))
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
			platform::DeviceMemoryTag tag("prop instances");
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
	}

	void LoadPropModel(std::string_view name)
	{
		LoadModel(name);
	}

	std::shared_ptr<const StaticProps> StaticPropsOf(std::span<const world::Prop> placed, const AmbientFn& ambientAt)
	{
		if (placed.empty())
			return nullptr;
		auto props = std::make_shared<StaticProps>();
		std::map<std::pair<std::string, int>, std::size_t, std::less<>> groupOf;
		auto add = [&](std::string_view name, int skin, const math::Vector3d& origin, const float angles[3], double scale, Fade fade,
					   const std::vector<math::Vector3f>& vertexLight) {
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
			// baked light for every vertex its LODs draw, while the texture has room
			auto lightVertices = group.model->lightVertices;
			auto texels = props->lightTexels.size() / 4;
			if (!vertexLight.empty() && vertexLight.size() < lightVertices)
				Log::Warning("static props: {} has baked light for {} vertices, its LODs draw {}: lit by the ambient light instead", name,
					vertexLight.size(), lightVertices);
			math::Vector3f mean{};
			if (lightVertices > 0 && vertexLight.size() >= lightVertices && texels + lightVertices <= LightTextureWidth * LightTextureHeight)
			{
				instance.lightFirst = static_cast<float>(texels);
				for (std::size_t v = 0; v < lightVertices; ++v)
				{
					const auto& c = vertexLight[v];
					props->lightTexels.insert(props->lightTexels.end(), {Half(c.x), Half(c.y), Half(c.z), Half(1.0f)});
					mean.x += c.x;
					mean.y += c.y;
					mean.z += c.z;
				}
				float count = static_cast<float>(lightVertices);
				mean = {mean.x / count, mean.y / count, mean.z / count};
			}
			group.instances.push_back(instance);
			group.meanLight.push_back(mean);
			// light where the engine takes it: the middle of the prop's bounds
			const auto& bounds = group.model->lods.front().bounds;
			auto middle = (bounds.min + bounds.max) * 0.5 * scale;
			auto at = origin;
			for (std::size_t r = 0; r < 3; ++r)
				at[r] += rotation[r][0] * middle.x + rotation[r][1] * middle.y + rotation[r][2] * middle.z;
			group.lightAt.push_back(at);
			group.radii.push_back(static_cast<float>(math::Length(bounds.max - bounds.min) * 0.5 * scale));
			group.fades.push_back(fade);
			group.locals.emplace_back();
		};
		for (const auto& prop : placed)
		{
			const float angles[3] = {prop.angles.x, prop.angles.y, prop.angles.z};
			// as vbsp turns prop_static's keys into the lump's
			auto fade = FadeOf(prop.fadeMax > 0.0f, prop.fadeMin < 0.0f ? prop.fadeMax : prop.fadeMin, prop.fadeMax);
			add(prop.model, prop.skin, prop.origin, angles, prop.scale > 0.0f ? prop.scale : 1.0, fade, prop.vertexLight);
		}
		if (props->groups.empty())
			return nullptr;
		for (auto& group : props->groups)
		{
			math::Vector3d low{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
			math::Vector3d high = low * -1.0;
			group.fadeSq = 0.0f;
			for (std::size_t i = 0; i < group.instances.size(); ++i)
			{
				world::ModelLightState state;
				state.cube = ambientAt(group.lightAt[i]);
				Light(group, i, state);
				// their origins too, which they fade by
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					double origin = group.instances[i].rows[axis][3];
					low[axis] = std::min({low[axis], group.lightAt[i][axis] - group.radii[i], origin});
					high[axis] = std::max({high[axis], group.lightAt[i][axis] + group.radii[i], origin});
				}
				const auto& fade = group.fades[i];
				group.fadeSq = fade.maxSq < 0.0f || group.fadeSq < 0.0f ? -1.0f : std::max(group.fadeSq, fade.maxSq);
			}
			group.middle = (low + high) * 0.5;
			group.radius = static_cast<float>(math::Length(high - low) * 0.5);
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

	std::shared_ptr<const PropField> PropFieldOf(std::span<const PropPlacement> placements, double tileSize)
	{
		if (!(tileSize > 0.0))
			return nullptr;
		auto field = std::make_shared<PropField>();
		std::map<std::pair<const Model*, int>, std::uint32_t> kindIndex;
		for (const auto& placement : placements)
		{
			if (!placement.props)
				continue;
			auto& kinds = field->kindsOf.emplace_back();
			for (const auto& group : placement.props->groups)
			{
				auto [found, added] = kindIndex.try_emplace({group.model.get(), group.skin}, static_cast<std::uint32_t>(field->kinds.size()));
				if (added)
					field->kinds.push_back({group.model, group.skin});
				kinds.push_back(found->second);
			}
			field->placements.push_back(placement);
		}
		if (field->placements.empty())
			return nullptr;
		// tiles by root, as placed at their corners
		std::map<std::pair<std::int64_t, std::int64_t>, std::map<std::uint32_t, FieldTile>> roots;
		constexpr std::int64_t RootTiles = 1ll << FieldRootLevels;
		for (std::size_t p = 0; p < field->placements.size(); ++p)
		{
			const auto& origin = field->placements[p].origin;
			auto x = static_cast<std::int64_t>(std::floor(origin.x / tileSize + 1e-6));
			auto y = static_cast<std::int64_t>(std::floor(origin.y / tileSize + 1e-6));
			auto rx = FloorDivide(x, RootTiles), ry = FloorDivide(y, RootTiles);
			auto code = Morton(static_cast<std::uint32_t>(x - rx * RootTiles), static_cast<std::uint32_t>(y - ry * RootTiles));
			auto& tile = roots[{rx, ry}][code];
			tile.morton = code;
			tile.placements.push_back(static_cast<std::uint32_t>(p));
		}
		for (auto& [key, tiles] : roots)
		{
			auto rootIndex = static_cast<std::uint32_t>(field->roots.size());
			auto& root = field->roots.emplace_back();
			root.anchor = {static_cast<double>(key.first * RootTiles) * tileSize, static_cast<double>(key.second * RootTiles) * tileSize, 0.0};
			root.instances.resize(field->kinds.size());
			std::vector<FieldTile> sorted;
			for (auto& [code, tile] : tiles)
				sorted.push_back(std::move(tile));
			auto node = BuildNode(*field, rootIndex, FieldRootLevels, sorted);
			field->roots[rootIndex].node = node;
		}
		return field;
	}

	namespace
	{
		/// Impostors made a pass at most, the rest drawn as models until theirs are made
		constexpr int ImpostorsMadePerPass = 1;

		/// A placement's props in the view's frame
		Placed PlacedAt(const PropPlacement& placement, const math::Vector3d& frame)
		{
			// counter-clockwise quarter turns about z, then the move into the view's frame
			int turns = ((placement.quarterTurns % 4) + 4) % 4;
			float c = turns == 0 ? 1.0f : turns == 2 ? -1.0f : 0.0f;
			float s = turns == 1 ? 1.0f : turns == 3 ? -1.0f : 0.0f;
			auto offset = placement.origin - frame;
			return {placement.props, {c, -s, 0.0f, static_cast<float>(offset.x), s, c, 0.0f, static_cast<float>(offset.y), 0.0f, 0.0f, 1.0f,
										 static_cast<float>(offset.z)}};
		}

		/// A run of a root's props of a kind, drawn as impostors
		struct FarDraw
		{
			const PropField::Root* root = nullptr;
			std::uint32_t kind = 0;
			std::uint32_t first = 0;
			std::uint32_t count = 0;
			/// To its node
			double distance = 0.0;
		};

		bool BoxInView(const Seen& seen, const math::Vector3d& low, const math::Vector3d& high)
		{
			for (const auto& p : seen.planes)
			{
				double x = p[0] >= 0.0f ? high.x : low.x, y = p[1] >= 0.0f ? high.y : low.y, z = p[2] >= 0.0f ? high.z : low.z;
				if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0)
					return false;
			}
			return true;
		}

		/// The field's nodes from the roots down. A node far enough off for a kind's largest to be under ImpostorPixels
		/// draws all of that kind under it as impostors, and a water view leaves them out from WaterImpostorScale times
		/// that. A tile's other props are drawn as models. Returns the nodes looked at. Render thread
		long long Walk(Gpu& gpu, IDirect3DDevice9& device, const PropField& field, const math::Vector3d& frame, const std::array<float, 3>& eye,
			const Seen& seen, const std::optional<WaterSide>& side, bool waterView, double reach, double from, std::vector<Placed>& models,
			std::vector<FarDraw>& impostors)
		{
			float pixels = waterView ? ImpostorPixels * WaterImpostorScale : ImpostorPixels;
			int made = 0;
			// by kind: 0 not looked at this pass, 1 has an impostor, 2 has none yet
			std::vector<std::uint8_t> impostorOf(field.kinds.size());
			auto ready = [&](std::uint32_t kind) {
				if (impostorOf[kind] != 0)
					return impostorOf[kind] == 1;
				const auto& k = field.kinds[kind];
				bool has = false;
				if (auto found = k.model->impostors.find(k.skin); found != k.model->impostors.end() && found->second.tried)
					has = found->second.albedo != nullptr;
				else if (made < ImpostorsMadePerPass)
				{
					++made;
					ProfileTimer timer(ProfilePart::ImpostorsMade, 1);
					has = MakeImpostor(gpu, device, *k.model, k.skin);
				}
				else
					return false;
				impostorOf[kind] = has ? 1 : 2;
				return has;
			};
			// by kind, whether the node being looked at or one above it drew them as impostors or left them out
			std::vector<std::uint8_t> done(field.kinds.size());
			// the kinds marked done, the deepest node's last
			std::vector<std::uint32_t> marked;
			math::Vector3d at{eye[0], eye[1], eye[2]};
			long long looked = 0;
			auto visit = [&](this auto& self, std::int32_t index) -> void {
				++looked;
				const auto& node = field.nodes[static_cast<std::size_t>(index)];
				auto low = node.min - frame, high = node.max - frame;
				if (!BoxInView(seen, low, high) || (side && (side->above ? high.z < side->height : low.z > side->height)))
					return;
				math::Vector3d nearest{std::clamp(at.x, low.x, high.x), std::clamp(at.y, low.y, high.y), std::clamp(at.z, low.z, high.z)};
				double distance = math::Length(nearest - at);
				double middle = seen.depth[3], spread = 0.0;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					middle += seen.depth[axis] * (low[axis] + high[axis]) * 0.5;
					spread += std::abs(seen.depth[axis]) * (high[axis] - low[axis]) * 0.5;
				}
				if (middle - spread > reach || middle + spread < from)
					return;
				auto mark = marked.size();
				// a child only has kinds its parent has
				bool left = false;
				for (const auto& range : node.ranges)
				{
					if (done[range.kind])
						continue;
					if (range.fadeSq >= 0.0f && distance * distance >= range.fadeSq)
						marked.push_back(range.kind);
					// the water's reflection and refraction leave far props out
					else if (distance * pixels >= range.radius * seen.pixelsAtOne && (waterView || ready(range.kind)))
					{
						if (!waterView)
							impostors.push_back({&field.roots[node.root], range.kind, range.first, range.count, distance});
						marked.push_back(range.kind);
					}
					else
						left = true;
				}
				for (auto k = mark; k < marked.size(); ++k)
					done[marked[k]] = 1;
				if (left && !node.leaf)
				{
					for (auto child : node.children)
					{
						if (child >= 0)
							self(child);
					}
				}
				else if (left)
				{
					for (auto p : node.placements)
					{
						const auto& kinds = field.kindsOf[p];
						std::size_t skipped = 0;
						for (auto kind : kinds)
							skipped += done[kind];
						if (skipped == kinds.size())
							continue;
						auto& placed = models.emplace_back(PlacedAt(field.placements[p], frame));
						if (skipped == 0)
							continue;
						placed.skip.resize(kinds.size());
						for (std::size_t g = 0; g < kinds.size(); ++g)
							placed.skip[g] = static_cast<char>(done[kinds[g]]);
					}
				}
				for (auto k = mark; k < marked.size(); ++k)
					done[marked[k]] = 0;
				marked.resize(mark);
			};
			for (const auto& root : field.roots)
			{
				if (root.node >= 0)
					visit(root.node);
			}
			return looked;
		}

		/// A root's impostor buffers, made the first time it's drawn. Render thread
		void MakeRootBuffers(IDirect3DDevice9& device, const PropField::Root& root)
		{
			if (root.made)
				return;
			root.made = true;
			platform::DeviceMemoryTag tag("impostor instances");
			root.gpu.assign(root.instances.size(), nullptr);
			for (std::size_t kind = 0; kind < root.instances.size(); ++kind)
			{
				const auto& list = root.instances[kind];
				if (!list.empty())
					root.gpu[kind] = VertexBuffer(device, list.data(), list.size() * sizeof(ImpostorInstance));
			}
			root.instances = {};
		}

		/// The far props as impostors, after the models: the view's constants and fog are set. Render thread
		void DrawFar(Gpu& gpu, IDirect3DDevice9& device, const PropField& field, const std::vector<FarDraw>& impostors, const math::Vector3d& frame,
			const std::array<float, 3>& eye, const std::optional<WaterSide>& side)
		{
			if (impostors.empty())
				return;
			auto& stats = StatsNow();
			device.SetVertexDeclaration(gpu.impostorDeclaration);
			device.SetVertexShader(gpu.impostorVs);
			device.SetPixelShader(gpu.impostorPs);
			device.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			const float eyeAt[4] = {eye[0], eye[1], eye[2], 0.0f};
			const float cut[4] = {side ? static_cast<float>(side->height) : 0.0f, side ? (side->above ? 1.0f : -1.0f) : 0.0f, 0.0f, 0.0f};
			device.SetVertexShaderConstantF(202, eyeAt, 1);
			device.SetVertexShaderConstantF(203, cut, 1);
			for (DWORD sampler = 0; sampler < 2; ++sampler)
			{
				device.SetSamplerState(sampler, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				device.SetSamplerState(sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				device.SetSamplerState(sampler, D3DSAMP_SRGBTEXTURE, TRUE);
			}
			device.SetStreamSource(0, gpu.quad, 0, 2 * sizeof(float));
			device.SetIndices(gpu.quadIndices);
			const PropField::Root* rootNow = nullptr;
			for (const auto& draw : impostors)
			{
				if (draw.root != rootNow)
				{
					rootNow = draw.root;
					MakeRootBuffers(device, *rootNow);
					auto offset = rootNow->anchor - frame;
					const float rows[12] = {1.0f, 0.0f, 0.0f, static_cast<float>(offset.x), 0.0f, 1.0f, 0.0f, static_cast<float>(offset.y), 0.0f, 0.0f, 1.0f,
						static_cast<float>(offset.z)};
					device.SetVertexShaderConstantF(4, rows, 3);
				}
				auto* buffer = draw.kind < rootNow->gpu.size() ? rootNow->gpu[draw.kind] : nullptr;
				if (!buffer || draw.count == 0)
					continue;
				const auto& kind = field.kinds[draw.kind];
				const auto& impostor = kind.model->impostors.at(kind.skin);
				device.SetTexture(0, impostor.albedo);
				device.SetTexture(1, impostor.normal);
				device.SetVertexShaderConstantF(208, impostor.covers.front().data(), static_cast<UINT>(impostor.covers.size()));
				device.SetStreamSource(1, buffer, draw.first * static_cast<UINT>(sizeof(ImpostorInstance)), sizeof(ImpostorInstance));
				device.SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | draw.count);
				device.SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1u);
				device.DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
				stats.impostors += draw.count;
				++stats.impostorDraws;
			}
			device.SetStreamSource(1, nullptr, 0, 0);
		}
	}

	void DrawPropField(const std::shared_ptr<const PropField>& field, bool mirrored, bool waterView, std::optional<WaterSide> side,
		std::optional<std::array<float, 4>> clip, double reach, double from, bool depthOnly)
	{
		if (!field || field->placements.empty())
			return;
		auto viewProjection = CurrentViewProjection();
		if (!viewProjection)
			return;
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		auto fog = FogConstants();
		auto eye = CurrentEye().value_or(std::array<float, 3>{});
		OnRenderThread([field, viewProjection = *viewProjection, frame, fog, eye, mirrored, waterView, side, clip, reach, from,
						   depthOnly](IDirect3DDevice9& device) {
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
			auto seen = SeenBy(device, viewProjection);
			// first, as making an impostor draws with its own state
			std::vector<Placed> placed;
			std::vector<FarDraw> impostors;
			{
				ProfileTimer timer(ProfilePart::PropWalk);
				timer.count = Walk(gpu, device, *field, frame, eye, seen, side, waterView, reach, from, placed, impostors);
			}
			if (clip)
			{
				device.SetClipPlane(0, clip->data());
				device.SetRenderState(D3DRS_CLIPPLANEENABLE, D3DCLIPPLANE0);
			}
			device.SetVertexDeclaration(gpu.declaration);
			device.SetVertexShaderConstantF(0, viewProjection.data(), 4);
			device.SetPixelShaderConstantF(2, fog.data(), 3);
			const float eyeAt[4] = {eye[0], eye[1], eye[2], 0.0f};
			device.SetPixelShaderConstantF(10, eyeAt, 1);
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
			device.SetRenderState(D3DRS_COLORWRITEENABLE, depthOnly ? 0 : 0xf);
			for (DWORD sampler = 0; sampler < 4; ++sampler)
			{
				device.SetSamplerState(sampler, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
				device.SetSamplerState(sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
				device.SetSamplerState(sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
				device.SetSamplerState(sampler, D3DSAMP_SRGBTEXTURE, sampler == 0 ? TRUE : FALSE);
			}
			// a texel a vertex
			device.SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
			device.SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
			device.SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
			device.SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
			device.SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
			device.SetSamplerState(D3DVERTEXTEXTURESAMPLER0, D3DSAMP_SRGBTEXTURE, FALSE);
			std::vector<Batch> batches;
			{
				ProfileTimer timer(ProfilePart::PropChoose);
				batches = Choose(gpu, device, placed, seen, viewProjection, eye, side);
				timer.count = static_cast<long long>(gpu.staged.size());
			}
			std::optional<ProfileTimer> modelsTimer;
			modelsTimer.emplace(ProfilePart::PropModels);
			if (batches.empty() || !Upload(gpu, device))
				batches.clear();
			const Placed* placedNow = nullptr;
			bool vertexLight = false;
			for (const auto& batch : batches)
			{
				if (batch.placed != placedNow)
				{
					placedNow = batch.placed;
					device.SetVertexShaderConstantF(4, placedNow->rows.data(), 3);
					device.SetPixelShaderConstantF(8, placedNow->rows.data(), 2);
					auto* lightTexture = gpu.vertexLight ? LightTexture(device, *placedNow->props) : nullptr;
					vertexLight = lightTexture != nullptr;
					device.SetTexture(D3DVERTEXTEXTURESAMPLER0, lightTexture);
					if (vertexLight)
					{
						D3DSURFACE_DESC desc{};
						lightTexture->GetLevelDesc(0, &desc);
						const float size[4] = {static_cast<float>(LightTextureWidth), 1.0f / static_cast<float>(LightTextureWidth),
							1.0f / static_cast<float>(desc.Height), 0.0f};
						device.SetVertexShaderConstantF(7, size, 1);
					}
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
					device.SetVertexShader(gpu.vertexShaders[material->unlit ? 1 : bump ? 2 : vertexLight ? 3 : 0]);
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
					++modelsTimer->count;
				}
			}
			device.SetStreamSource(1, nullptr, 0, 0);
			device.SetTexture(D3DVERTEXTEXTURESAMPLER0, nullptr);
			modelsTimer.reset();
			{
				ProfileTimer timer(ProfilePart::PropImpostors);
				// nearest first, which hides more of the rest from the pixel shader
				std::ranges::sort(impostors, {}, &FarDraw::distance);
				for (const auto& draw : impostors)
					timer.count += draw.count;
				DrawFar(gpu, device, *field, impostors, frame, eye, side);
			}
			if (stats.on && std::chrono::steady_clock::now() - stats.since > std::chrono::seconds(5))
			{
				double passes = static_cast<double>(std::max(stats.passes, 1ll));
				std::string lods;
				for (auto count : stats.lods)
					lods += std::format(" {:.0f}", count / passes);
				Log::Info("static prop stats: {:.1f} draws, {:.0f} props a pass (by LOD{}), {:.0f} out of view, {:.0f} faded out, {:.1f} meshes left out, "
						  "{:.0f} impostors in {:.1f} draws",
					stats.draws / passes, stats.instances / passes, lods, stats.culled / passes, stats.faded / passes, stats.skipped / passes,
					stats.impostors / passes, stats.impostorDraws / passes);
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

	std::array<float, 12> ViewFogConstants()
	{
		return FogConstants();
	}
}
