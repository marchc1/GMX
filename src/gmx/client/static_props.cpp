#include "gmx/client/static_props.h"

#include "gmx/client/bsp_insert_renderer.h"
#include "gmx/client/render_space.h"
#include "gmx/client/render_thread.h"
#include "gmx/engine/double_queries.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"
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

		std::string Normalized(std::string_view name)
		{
			std::string out(name);
			for (auto& c : out)
				c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return out;
		}

		/// From the game's search paths: IBaseFileSystem's Read, Open, Close, Seek and Tell. Size is overloaded, so its
		/// slot isn't certain
		std::optional<std::vector<std::uint8_t>> ReadGameFile(const std::string& name)
		{
			static void* files = [] {
				auto* module = GetModuleHandleA("filesystem_stdio.dll");
				auto create = module ? reinterpret_cast<void* (*)(const char*, int*)>(GetProcAddress(module, "CreateInterface")) : nullptr;
				return create ? create("VBaseFileSystem011", nullptr) : nullptr;
			}();
			if (!files)
				return std::nullopt;
			auto* handle = Virtual<void* (*)(void*, const char*, const char*, const char*)>(files, 2)(files, name.c_str(), "rb", "GAME");
			if (!handle)
				return std::nullopt;
			Virtual<void (*)(void*, void*, int, int)>(files, 4)(files, handle, 0, 2);
			auto size = Virtual<unsigned (*)(void*, void*)>(files, 5)(files, handle);
			Virtual<void (*)(void*, void*, int, int)>(files, 4)(files, handle, 0, 0);
			// a read can stop short, in VPKs
			std::vector<std::uint8_t> bytes(size);
			std::size_t got = 0;
			while (got < bytes.size())
			{
				auto read = Virtual<int (*)(void*, void*, int, void*)>(files, 0)(files, bytes.data() + got, static_cast<int>(bytes.size() - got), handle);
				if (read <= 0)
					break;
				got += static_cast<std::size_t>(read);
			}
			Virtual<void (*)(void*, void*)>(files, 3)(files, handle);
			if (got != bytes.size())
			{
				Log::Warning("static props: {} read {} of {} bytes", name, got, bytes.size());
				return std::nullopt;
			}
			return bytes;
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
		/// -y, +z and -z, then how faded in it is in the view, 1 solid
		struct Instance
		{
			float rows[3][4];
			float cube[6][3];
			float fade = 1.0f;
		};
		static_assert(sizeof(Instance) == 124);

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
			std::vector<Fade> fades;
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

		std::optional<world::Vmt> LoadVmt(const std::string& path)
		{
			auto bytes = ReadGameFile(path);
			if (!bytes)
				return std::nullopt;
			auto vmt = world::ParseVmt(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
			if (!vmt)
				return std::nullopt;
			if (vmt->shader == "patch" && !vmt->include.empty())
			{
				auto included = LoadVmt(Normalized(vmt->include));
				if (!included)
					return std::nullopt;
				return world::Patched(*included, *vmt);
			}
			return *vmt;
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
				if (auto color = vmt->Get("$color2"))
				{
					std::array<float, 3> rgb{};
					int found = 0;
					std::string text(*color);
					for (auto& c : text)
						if (c == '[' || c == ']' || c == '{' || c == '}')
							c = ' ';
					const char* at = text.c_str();
					char* end = nullptr;
					for (; found < 3; ++found)
					{
						rgb[static_cast<std::size_t>(found)] = std::strtof(at, &end);
						if (end == at)
							break;
						at = end;
					}
					if (found == 3)
						material->color = rgb;
				}
				material->alphaTest = vmt->Flag("$alphatest") || vmt->Flag("$translucent");
				material->alphaReference = static_cast<float>(vmt->Number("$alphatestreference").value_or(material->alphaTest && vmt->Flag("$translucent") ? 0.5 : 0.7));
				material->noCull = vmt->Flag("$nocull");
				material->unlit = vmt->shader == "unlitgeneric";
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

		void Light(Group& group, const world::ModelLighting& lighting)
		{
			for (std::size_t i = 0; i < group.instances.size(); ++i)
			{
				world::LightCube cube;
				const auto& at = group.lightAt[i];
				if (!lighting.AmbientAt(lighting.LeafAt(at), at, cube))
					cube = {};
				for (std::size_t face = 0; face < 6; ++face)
				{
					group.instances[i].cube[face][0] = cube.faces[face].x;
					group.instances[i].cube[face][1] = cube.faces[face].y;
					group.instances[i].cube[face][2] = cube.faces[face].z;
				}
			}
		}

		constexpr const char* ShaderSource = R"(
float4 viewProjection[4] : register(c0);
// the placement: the insert's coordinates to the view's frame
float4 placement[3] : register(c4);
float4 sunDirection : register(c7);
float4 sunColour : register(c8);

struct VsIn
{
	float3 position : POSITION;
	float3 normal : NORMAL;
	float2 uv : TEXCOORD0;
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
};

struct VsOut
{
	float4 position : POSITION;
	float2 uv : TEXCOORD0;
	float3 light : TEXCOORD1;
	// x projected z, as range fog takes it, y the height, z the fade
	float3 fogPlace : TEXCOORD2;
};

VsOut Vs(VsIn i)
{
	VsOut o;
	float4 model = float4(i.position, 1.0);
	float4 local = float4(dot(i.row0, model), dot(i.row1, model), dot(i.row2, model), 1.0);
	float4 world = float4(dot(placement[0], local), dot(placement[1], local), dot(placement[2], local), 1.0);
	o.position = float4(dot(viewProjection[0], world), dot(viewProjection[1], world), dot(viewProjection[2], world), dot(viewProjection[3], world));
	o.fogPlace = float3(o.position.z, world.z, i.fade);
	o.uv = i.uv;
	float3 normal = normalize(float3(dot(i.row0.xyz, i.normal), dot(i.row1.xyz, i.normal), dot(i.row2.xyz, i.normal)));
	float3 turned = float3(dot(placement[0].xyz, normal), dot(placement[1].xyz, normal), dot(placement[2].xyz, normal));
	float3 n2 = normal * normal;
	float3 ambient = n2.x * (normal.x >= 0 ? i.cubeXPos : i.cubeXNeg) + n2.y * (normal.y >= 0 ? i.cubeYPos : i.cubeYNeg) +
		n2.z * (normal.z >= 0 ? i.cubeZPos : i.cubeZNeg);
	o.light = ambient + sunColour.rgb * saturate(dot(turned, -sunDirection.xyz));
#ifdef UNLIT
	o.light = float3(1, 1, 1);
#endif
	return o;
}

sampler2D baseTexture : register(s0);
sampler2D detailTexture : register(s1);
float4 colour : register(c0);
// x scale, y blend factor, z alpha test reference
float4 detailAndAlpha : register(c1);
// as the shader API sets PSREG_FOG_PARAMS: start / (end - start), the water's height, max density, 1 / (end - start)
float4 fogParams : register(c2);
// linear, w 1 for water's fog
float4 fogColour : register(c3);
// x the eye's height, y the HDR tone mapping scale
float4 eyeAndScale : register(c4);

// common_ps_fxc.h's CalcPixelFogFactor and BlendPixelFog
float3 Fogged(float3 colour, VsOut i)
{
	if (fogColour.w > 0)
	{
		float underWater = saturate((fogParams.y - i.fogPlace.y) / (eyeAndScale.x - i.fogPlace.y));
		return lerp(colour, fogColour.rgb, saturate(underWater * i.fogPlace.x * fogParams.w));
	}
	float fog = saturate(min(fogParams.z, i.fogPlace.x * fogParams.w - fogParams.x));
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
	clip(i.fogPlace.z - Dither(pixel));
	float4 albedo = tex2D(baseTexture, i.uv);
#ifdef ALPHATEST
	clip(albedo.a - detailAndAlpha.z);
#endif
#ifdef DETAIL
	float3 detail = tex2D(detailTexture, i.uv * detailAndAlpha.x).rgb;
	albedo.rgb *= lerp(float3(1, 1, 1), 2.0 * detail, detailAndAlpha.y);
#endif
	return float4(Fogged(albedo.rgb * colour.rgb * i.light * eyeAndScale.y, i), 1.0);
}
)";

		using D3DCompileFn = HRESULT(WINAPI*)(const void*, SIZE_T, const char*, const D3D_SHADER_MACRO*, void*, const char*, const char*, UINT,
			UINT, ID3DBlob**, ID3DBlob**);

		enum PixelVariant : unsigned
		{
			DetailVariant = 1,
			AlphaTestVariant = 2,
			UnlitVariant = 4,
			Variants = 8,
		};

		/// Render thread
		struct Gpu
		{
			bool tried = false;
			bool failed = false;
			D3DCompileFn compile = nullptr;
			IDirect3DVertexDeclaration9* declaration = nullptr;
			std::array<IDirect3DVertexShader9*, 2> vertexShaders{};
			std::array<IDirect3DPixelShader9*, Variants> pixelShaders{};
			std::array<bool, Variants> pixelTried{};
			/// The instances drawn in a pass, filled again each pass
			IDirect3DVertexBuffer9* instances = nullptr;
			std::size_t capacity = 0;
			std::vector<Instance> staged;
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
			macros.push_back({nullptr, nullptr});
			ID3DBlob* code = nullptr;
			ID3DBlob* errors = nullptr;
			if (FAILED(gpu.compile(ShaderSource, std::strlen(ShaderSource), "gmx static props", macros.data(), nullptr, entry, target, 0, 0, &code,
					&errors)))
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
			for (unsigned unlit : {0u, 1u})
			{
				auto* code = Compile(gpu, "Vs", "vs_3_0", unlit ? UnlitVariant : 0u);
				if (!code)
					return false;
				auto made = device.CreateVertexShader(static_cast<const DWORD*>(code->GetBufferPointer()), &gpu.vertexShaders[unlit]);
				code->Release();
				if (FAILED(made))
					return false;
			}
			const D3DVERTEXELEMENT9 elements[] = {
				{0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
				{0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0},
				{0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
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
				D3DDECL_END(),
			};
			if (FAILED(device.CreateVertexDeclaration(elements, &gpu.declaration)))
				return false;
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
	};

	namespace
	{
		/// An insert placement's props, and the move from its coordinates to the view's frame as 3 rows
		struct Placed
		{
			std::shared_ptr<const StaticProps> props;
			std::array<float, 12> rows;
		};

		/// A group's props at one LOD, gpu.staged's [first, first + count)
		struct Batch
		{
			const Placed* placed = nullptr;
			const Group* group = nullptr;
			std::size_t lod = 0;
			UINT first = 0;
			UINT count = 0;
		};

		constexpr std::size_t MaxLods = 8;

		/// The props in view into gpu.staged, each at the LOD the engine would draw it at. Render thread
		std::vector<Batch> Choose(Gpu& gpu, IDirect3DDevice9& device, const std::vector<Placed>& placed, const std::array<float, 16>& m,
			const std::array<float, 3>& eye)
		{
			auto& stats = StatsNow();
			gpu.staged.clear();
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
						batches.push_back({&place, &group, lod, static_cast<UINT>(gpu.staged.size()), static_cast<UINT>(chosen[lod].size())});
						for (auto [i, fade] : chosen[lod])
						{
							gpu.staged.push_back(group.instances[i]);
							gpu.staged.back().fade = fade;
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
	}

	std::shared_ptr<const StaticProps> StaticPropsOf(const gmxbsp::Map& map, std::span<const world::Prop> more,
		const world::ModelLighting& lighting)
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
			group.fades.push_back(fade);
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
		for (auto& group : props->groups)
			Light(group, lighting);
		return props;
	}

	std::size_t PropCount(const StaticProps& props)
	{
		std::size_t count = 0;
		for (const auto& group : props.groups)
			count += group.instances.size();
		return count;
	}

	std::shared_ptr<const StaticProps> Relit(const StaticProps& props, const world::ModelLighting& lighting)
	{
		auto relit = std::make_shared<StaticProps>();
		for (const auto& group : props.groups)
		{
			relit->groups.push_back(group);
			Light(relit->groups.back(), lighting);
		}
		return relit;
	}

	void DrawStaticProps(std::span<const PropPlacement> placements)
	{
		if (placements.empty())
			return;
		auto viewProjection = CurrentViewProjection();
		if (!viewProjection)
			return;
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
			placed.push_back({placement.props, {c, -s, 0.0f, static_cast<float>(offset.x), s, c, 0.0f, static_cast<float>(offset.y), 0.0f, 0.0f,
										  1.0f, static_cast<float>(offset.z)}});
		}
		std::array<float, 4> sunDirection{0.0f, 0.0f, -1.0f, 0.0f};
		std::array<float, 4> sunColour{};
		if (auto sky = WorldSky())
		{
			auto d = math::Normalized(sky->direction);
			sunDirection = {static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z), 0.0f};
			sunColour = {static_cast<float>(sky->sun.x / 255.0), static_cast<float>(sky->sun.y / 255.0), static_cast<float>(sky->sun.z / 255.0), 0.0f};
		}
		auto fog = FogConstants();
		auto eye = CurrentEye().value_or(std::array<float, 3>{});
		OnRenderThread([placed = std::move(placed), viewProjection = *viewProjection, sunDirection, sunColour, fog, eye](IDirect3DDevice9& device) {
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
			device.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
			device.SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			device.SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device.SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			device.SetRenderState(D3DRS_STENCILENABLE, FALSE);
			device.SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			device.SetRenderState(D3DRS_FOGENABLE, FALSE);
			// lit in linear space like VertexLitGeneric: sRGB base reads and writes, mod2x details read as they are
			device.SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE);
			device.SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
			for (DWORD sampler = 0; sampler < 2; ++sampler)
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
				}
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
					unsigned variant = (detail ? DetailVariant : 0u) | (material->alphaTest ? AlphaTestVariant : 0u) |
						(material->unlit ? UnlitVariant : 0u);
					auto* pixelShader = PixelShader(gpu, device, variant);
					if (!pixelShader)
					{
						++stats.skipped;
						continue;
					}
					device.SetVertexShader(gpu.vertexShaders[material->unlit ? 1 : 0]);
					device.SetPixelShader(pixelShader);
					const float colour[4] = {material->color[0], material->color[1], material->color[2], 1.0f};
					const float detailAndAlpha[4] = {material->detailScale, material->detailBlend, material->alphaReference, 0.0f};
					device.SetPixelShaderConstantF(0, colour, 1);
					device.SetPixelShaderConstantF(1, detailAndAlpha, 1);
					device.SetTexture(0, material->base->gpu);
					device.SetTexture(1, detail ? material->detail->gpu : nullptr);
					// Source's models are wound clockwise from the front
					device.SetRenderState(D3DRS_CULLMODE, material->noCull ? D3DCULL_NONE : D3DCULL_CCW);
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
