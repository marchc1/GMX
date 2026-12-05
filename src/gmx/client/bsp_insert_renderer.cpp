#include "gmx/client/bsp_insert_renderer.h"

#include "gmx/client/game_files.h"
#include "gmx/client/render_space.h"
#include "gmx/client/shader_dll_patch.h"
#include "gmx/client/shadow_direction.h"
#include "gmx/client/static_props.h"
#include "gmx/client/sun_shadow_pass.h"
#include "gmx/client/sun_shadows.h"
#include "gmx/client/world_shader.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/engine/client_view_patch.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/bsp_insert_collision.h"
#include "gmx/engine/map_files_patch.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"
#include "gmx/world/brush_faces.h"
#include "gmx/world/chunk_compiler.h"
#include "gmx/world/chunks.h"
#include "gmx/world/face_mesh.h"
#include "gmx/world/far_cells.h"
#include "gmx/world/bsp_insert_generators.h"
#include "gmx/world/bsp_insert_mesh.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/relight.h"
#include "gmx/world/studio_model.h"
#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <thread>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <vector>
#include <windows.h>

namespace gmx::client
{
	namespace
	{
		// Slots in 2026.09.17

		// IMaterialSystem
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";
		constexpr int CreateMaterialSlot = 70;
		constexpr int FindMaterialSlot = 71;
		constexpr int GetRenderContextSlot = 98;
		/// CreateNamedTextureFromBitsEx(name, group, width, height, mips, format, size, bits, flags), which copies the bits
		constexpr int CreateTextureFromBitsSlot = 127;
		// IMaterialSystemHardwareConfig
		constexpr const char* HardwareConfigVersion = "MaterialSystemHardwareConfig012";
		constexpr int GetHdrTypeSlot = 54;
		// IMatRenderContext, which GMod builds without IRefCounted
		constexpr int BeginRenderSlot = 0;
		constexpr int EndRenderSlot = 1;
		constexpr int BindSlot = 7;
		constexpr int BindLightmapPageSlot = 8;
		constexpr int ClearBuffersSlot = 10;
		constexpr int MatrixModeSlot = 18;
		constexpr int PushMatrixSlot = 19;
		constexpr int PopMatrixSlot = 20;
		/// MultMatrixLocal(const matrix3x4_t&): the current matrix times it (materialsystem.dll 0x180038c50 in 2026.09.17).
		/// Slot 23, MultMatrix, multiplies on the other side
		constexpr int MultMatrixLocalSlot = 25;
		/// MultMatrix(const matrix3x4_t&): it times the current matrix
		constexpr int MultMatrixSlot = 23;
		constexpr int TranslateSlot = 34;
		constexpr int CreateStaticMeshSlot = 52;
		constexpr int DestroyStaticMeshSlot = 53;
		/// Binds the texture as lightmap page -3, the user's
		constexpr int BindLightmapTextureSlot = 108;
		constexpr int SetIntParameterSlot = 113;
		// IMesh
		constexpr int DrawSlot = 13;
		constexpr int LockMeshSlot = 18;
		constexpr int UnlockMeshSlot = 21;
		// IMaterial
		constexpr int MappingWidthSlot = 4;
		constexpr int MappingHeightSlot = 5;
		constexpr int MaterialAddRefSlot = 12;
		constexpr int MaterialReleaseSlot = 13;
		constexpr int IsTranslucentSlot = 17;
		constexpr int AlphaModulateSlot = 27;
		constexpr int ColorModulateSlot = 28;
		constexpr int VertexFormatSlot = 20;
		constexpr int FindVarSlot = 11;
		constexpr int HasProxySlot = 21;
		constexpr int ShaderParamCountSlot = 40;
		constexpr int ShaderParamsSlot = 41;
		constexpr int ShaderNameSlot = 49;
		constexpr int RecomputeSnapshotsSlot = 16;
		constexpr int SetVarFlagSlot = 29;
		constexpr int GetVarFlagSlot = 30;
		// IMaterialVar
		constexpr int VarNameSlot = 1;
		constexpr int VarStringSlot = 6;
		constexpr int VarIsDefinedSlot = 17;
		constexpr int VarCopyFromSlot = 22;
		// ITexture
		constexpr int TextureAddRefSlot = 10;
		constexpr int TextureReleaseSlot = 11;

		constexpr int MaterialProjection = 1;
		constexpr int MaterialModel = 10;
		constexpr int WhiteLightmapPage = -1;
		/// VERTEX_FORMAT_COMPRESSED, which WorldStaticMeshCreate clears
		constexpr std::uint64_t CompressedVertices = 0x400;
		constexpr std::uint64_t VertexPosition = 0x1;
		/// DRAWWORLDLISTS_DRAW_SHADOWDEPTH
		constexpr unsigned long ShadowDepthPass = 0x40;
		/// DRAWWORLDLISTS_DRAW_WATERSURFACE, DRAWWORLDLISTS_DRAW_REFRACTION and DRAWWORLDLISTS_DRAW_REFLECTION
		constexpr unsigned long WaterSurfacePass = 0x8;
		constexpr unsigned long RefractionPass = 0x80;
		constexpr unsigned long ReflectionPass = 0x100;
		// ImageFormat
		constexpr int Rgba8888 = 0;
		constexpr int Rgba16161616F = 24;
		constexpr int Rgba16161616 = 25;
		// TEXTUREFLAGS: clamped, no mips or LOD, and sRGB for LDR as the engine's own pages
		constexpr int TextureFlags = 0x4 | 0x8 | 0x100 | 0x200;
		constexpr int SrgbFlag = 0x40;

		// MeshDesc_t: per attribute a stride, then pointers; IndexDesc_t after
		constexpr std::ptrdiff_t DescPositionSize = 0x00;
		constexpr std::ptrdiff_t DescNormalSize = 0x0c;
		constexpr std::ptrdiff_t DescColorSize = 0x10;
		constexpr std::ptrdiff_t DescSpecularSize = 0x14;
		constexpr std::ptrdiff_t DescTexCoordSize = 0x18;
		constexpr std::ptrdiff_t DescTangentSSize = 0x38;
		constexpr std::ptrdiff_t DescTangentTSize = 0x3c;
		constexpr std::ptrdiff_t DescPosition = 0x58;
		constexpr std::ptrdiff_t DescNormal = 0x70;
		constexpr std::ptrdiff_t DescColor = 0x78;
		constexpr std::ptrdiff_t DescSpecular = 0x80;
		constexpr std::ptrdiff_t DescTexCoord = 0x88;
		constexpr std::ptrdiff_t DescTangentS = 0xc8;
		constexpr std::ptrdiff_t DescTangentT = 0xd0;
		constexpr std::ptrdiff_t DescFirstVertex = 0xe8;
		constexpr std::ptrdiff_t DescIndices = 0xf0;
		constexpr std::ptrdiff_t DescIndexSize = 0x100;
		constexpr std::size_t DescSize = 0x108;

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		void* Interface(const char* module, const char* version)
		{
			using CreateInterfaceFn = void* (*)(const char* name, int* code);
			auto* handle = GetModuleHandleA(module);
			auto create = handle ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(handle, "CreateInterface")) : nullptr;
			return create ? create(version, nullptr) : nullptr;
		}

		struct Batch
		{
			void* material = nullptr;
			void* mesh = nullptr;
			int page = WhiteLightmapPage;
			bool translucent = false;
			bool water = false;
			/// In the map's coordinates
			math::Vector3f mins;
			math::Vector3f maxs;
		};

		/// Meshes, their lightmap pages and materials: a BSP-insert map's, or a group of chunks'
		struct Graphics
		{
			std::vector<void*> pages;
			/// Width and height of each page
			std::vector<std::pair<int, int>> pageSizes;
			std::vector<Batch> batches;
			/// Its pages leave the sun out: the shader draws it over them
			bool sunApart = false;
		};

		/// A relight pass: the map's pages and model lighting, and its mesh from far away coloured by them
		struct RelitPass
		{
			world::RelitBspInsert lit;
			world::BspInsertMesh distant;
			/// The static props' light, a state for each of their LightingPoints
			std::vector<world::ModelLightState> props;
			/// The passes run: 1 once lit
			int pass = 0;
			/// Its pages leave the sun out
			bool sunApart = false;
		};

		/// A map lit again with the world's sky by the relight queue, once at the fine quality. It waits in ready for the main
		/// thread
		struct RelightJob
		{
			std::atomic<bool> stop{false};
			std::mutex mutex;
			std::optional<RelitPass> ready;
			/// Runs a pass. False when stopped
			std::function<bool(int pass)> run;
			/// The queue's: the passes it's run, and whether one is running
			int passes = 0;
			bool busy = false;
			/// Where it is, to light the nearest first. Without, before the rest
			std::optional<math::Vector3d> at;

			~RelightJob() { stop = true; }
		};

		/// A fine pass is quick enough that a coarse one first only made the light change twice
		constexpr int RelightPasses = 1;

		/// A few passes at a time, each on a share of the light threads, the nearest to the viewer first, any map's first
		/// pass before another's next. A map's first pass makes its relighter on one thread, so several run together
		class RelightQueue
		{
		public:
			static constexpr int Workers = 4;

			~RelightQueue()
			{
				{
					std::scoped_lock lock(mutex_);
					quitting_ = true;
					for (const auto& weak : jobs_)
					{
						if (auto job = weak.lock(); job && job->busy)
							job->stop = true;
					}
				}
				wake_.notify_all();
			}

			void Add(const std::shared_ptr<RelightJob>& job)
			{
				{
					std::scoped_lock lock(mutex_);
					jobs_.push_back(job);
					while (workers_.size() < Workers)
						workers_.emplace_back([this] { Work(); });
				}
				wake_.notify_all();
			}

			void SetViewer(const math::Vector3d& viewer)
			{
				std::scoped_lock lock(mutex_);
				viewer_ = viewer;
			}

		private:
			void Work()
			{
				SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
				for (;;)
				{
					std::shared_ptr<RelightJob> job;
					{
						std::unique_lock lock(mutex_);
						wake_.wait(lock, [&] { return quitting_ || Next(); });
						if (quitting_)
							return;
						job = Next();
						job->busy = true;
					}
					bool done = job->run(job->passes);
					{
						std::scoped_lock lock(mutex_);
						job->busy = false;
						++job->passes;
						if (!done)
							job->passes = RelightPasses;
					}
					wake_.notify_all();
				}
			}

			/// Under the lock
			std::shared_ptr<RelightJob> Next()
			{
				std::erase_if(jobs_, [](const std::weak_ptr<RelightJob>& job) {
					auto held = job.lock();
					return !held || held->passes >= RelightPasses || !held->run;
				});
				std::shared_ptr<RelightJob> best;
				double bestDistance = 0.0;
				for (const auto& weak : jobs_)
				{
					auto job = weak.lock();
					if (job->busy)
						continue;
					double distance = job->at ? math::Length(*job->at - viewer_) : 0.0;
					if (!best || job->passes < best->passes || (job->passes == best->passes && distance < bestDistance))
					{
						best = job;
						bestDistance = distance;
					}
				}
				return best;
			}

			std::mutex mutex_;
			std::condition_variable wake_;
			std::vector<std::weak_ptr<RelightJob>> jobs_;
			math::Vector3d viewer_;
			bool quitting_ = false;
			std::vector<std::jthread> workers_;
		};

		RelightQueue& Relights()
		{
			static RelightQueue queue;
			return queue;
		}

		/// -gmx_light_threads N: how many threads light a BSP-insert, below normal priority
		constexpr std::string_view LightThreadsOption = "-gmx_light_threads";
		/// Relit on the CPU only, never the GPU
		constexpr std::string_view CpuLightOption = "-gmx_cpu_light";
		/// The sun baked into the lightmaps as vrad does, with no shadow maps
		constexpr std::string_view BakedSunOption = "-gmx_baked_sun";
		/// How lit each point is by the sun drawn instead of the world, tinted by its level
		constexpr std::string_view SunDebugOption = "-gmx_sun_debug";
		/// The share of the GPU's time relighting takes, the rest left for drawing. Its batches are short enough that frames
		/// get through between them
		constexpr float GpuLightShare = 1.0f;

		/// Half the CPU's threads, unless the launch option says
		int LightThreads()
		{
			if (auto value = platform::LaunchOptionValue(LightThreadsOption))
			{
				int asked = 0;
				if (std::from_chars(value->data(), value->data() + value->size(), asked).ec == std::errc{} && asked > 0)
					return asked;
			}
			return static_cast<int>(std::max(1u, std::thread::hardware_concurrency() / 2));
		}

		/// A BSP-insert map up close, and from past the loaded chunks
		struct BspInsertGraphics
		{
			std::shared_ptr<Graphics> full;
			std::shared_ptr<Graphics> distant;
			std::shared_ptr<const world::ModelLighting> lighting;
			std::shared_ptr<RelightJob> relight;
			/// Null without any
			std::shared_ptr<const StaticProps> props;
			std::vector<world::BspInsertWater> water;
		};

		/// A BSP-insert's water where it's placed, in the world
		struct PlacedWater
		{
			partition::Bounds bounds;
			double surfaceZ = 0.0;
			std::string material;
		};

		/// Opaque and unlit, coloured by its vertices: what BSP-inserts past the loaded chunks are drawn with
		constexpr const char* DistantMaterial = "debug/debugvertexcolor";
		/// The same see-through, for a preview
		constexpr const char* GhostMaterial = "debug/debugtranslucentvertexcolor";
		constexpr float GhostAlpha = 0.45f;

		/// How deep a mesh's skirts hang at a detail: an eighth of its cells
		double SkirtDepth(const world::World& world, int detail)
		{
			return std::ldexp(world.chunkSize, detail) / 8.0;
		}

		/// A coarse chunk out past the loaded ones, with the loaded chunks' columns cut out of its faces and mesh
		struct FarCell
		{
			std::vector<world::Brush> brushes;
			world::TriangleMesh mesh;
			std::vector<world::BspInsertPlacement> bspInserts;
			std::vector<world::Prop> props;
			/// Its props, in its coordinates from the bounds' corner
			std::shared_ptr<const StaticProps> staticProps;
			std::vector<world::ChunkKey> cutBy;
			std::shared_ptr<Graphics> graphics;
			partition::Bounds bounds;
			/// It has graphics
			bool built = false;
			/// The loaded chunks changed since its graphics were made
			bool stale = false;
			/// Where the viewer was when its mesh was last morphed
			math::Vector3d morphedFrom;
			/// Its mesh has morphs
			bool morphs = false;
		};

		struct Placement
		{
			std::shared_ptr<Graphics> graphics;
			math::Vector3d origin;
			int turns = 0;
			partition::Bounds bounds;
			/// What it's a placement of, for its props up close. Null far away
			const BspInsertGraphics* source = nullptr;
			/// Past the loaded chunks: drawn in the far pass
			bool farAway = false;
			/// Without a source, props of its own
			std::shared_ptr<const StaticProps> props;
		};

		/// With -gmx_island_stats: per frame averages, logged every few seconds
		struct Stats
		{
			bool on = false;
			std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
			int frames = 0;
			int passes = 0;
			long long draws = 0;
			long long binds = 0;
			long long placements = 0;
			double drawMs = 0.0;
			double updateMs = 0.0;
			/// The longest frame, and update, since the last log
			double worstFrameMs = 0.0;
			double worstUpdateMs = 0.0;
			std::optional<std::chrono::steady_clock::time_point> lastFrame;
			int wants = 0;
			double wantMs = 0.0;
			/// The sun's tiles drawn, and the time spent on them
			long long sunDraws = 0;
			double sunMs = 0.0;
		};

		constexpr std::string_view StatsOption = "-gmx_island_stats";
		/// BSP-inserts load as usual but aren't drawn
		constexpr std::string_view HiddenOption = "-gmx_no_island_draw";
		constexpr double StatsSeconds = 5.0;
		/// How long a frame spends making BSP-inserts' graphics from what the loader read
		constexpr double InsertMilliseconds = 8.0;
		/// How long a frame spends making far cells' graphics. The first lightmap page made in a frame waits for the render
		/// thread, about 5 ms, and the rest take half a millisecond, so a frame makes several
		constexpr double FarBuildMilliseconds = 8.0;
		/// Generated chunks kept for lighting neighbours
		constexpr std::size_t ChunksKept = 256;

		/// Chunks AreaChunks by AreaChunks on the same level are lit in one scene: theirs, and the chunks around them
		constexpr std::int64_t AreaChunks = 3;
		/// Areas' scenes kept for the chunks still to be lit in them
		constexpr std::size_t AreasKept = 6;

		/// A scene chunks are lit in, made once by the first of them
		struct RelightArea
		{
			std::once_flag made;
			std::shared_ptr<const world::RelightScene> scene;
			/// What its solid triangles were made from, from origin, and each chunk's of them
			world::TriangleMesh solid;
			std::map<world::ChunkKey, std::pair<std::size_t, std::size_t>> ranges;
			math::Vector3d origin;
		};

		/// Any thread
		class RelightAreas
		{
		public:
			/// The area chunk is in
			static world::ChunkKey AreaOf(const world::ChunkKey& chunk)
			{
				auto down = [](std::int64_t value) { return value >= 0 ? value / AreaChunks : -((-value + AreaChunks - 1) / AreaChunks); };
				return {down(chunk.x), down(chunk.y), chunk.z};
			}

			std::shared_ptr<RelightArea> Of(const world::ChunkKey& area)
			{
				std::scoped_lock lock(mutex_);
				auto& [held, used] = areas_[area];
				if (!held)
					held = std::make_shared<RelightArea>();
				used = ++asked_;
				while (areas_.size() > AreasKept)
				{
					auto oldest = std::min_element(areas_.begin(), areas_.end(), [](const auto& a, const auto& b) { return a.second.second < b.second.second; });
					areas_.erase(oldest);
				}
				return areas_[area].first;
			}

		private:
			std::mutex mutex_;
			std::map<world::ChunkKey, std::pair<std::shared_ptr<RelightArea>, std::uint64_t>> areas_;
			std::uint64_t asked_ = 0;
		};
		/// The far pass's near plane is never nearer
		constexpr double FarPassNearest = 64.0;

		/// What turns projection's depth into one from nearPlane to its far plane, as a matrix3x4_t to multiply it by.
		/// Nullopt for a projection it can't read
		std::optional<std::array<float, 12>> FarPassDepth(const std::array<float, 16>& projection, double nearPlane)
		{
			// clip w is the distance d along the view, clip z is a d + b, so depth is a + b / d
			double w = projection[14];
			if (std::abs(w) != 1.0 || projection[12] != 0.0f || projection[13] != 0.0f)
				return std::nullopt;
			double a = projection[10] / w;
			double b = projection[11];
			if (!(b < 0.0) || a > 1.0001)
				return std::nullopt;
			// a of 1 is the engine's projection with no far plane
			double b2 = -nearPlane;
			if (a < 0.9999)
			{
				double farPlane = b / (1.0 - a);
				if (!(farPlane > nearPlane))
					return std::nullopt;
				b2 = nearPlane * farPlane / (nearPlane - farPlane);
			}
			double a2 = -b2 / nearPlane;
			double scale = b2 / b;
			return std::array<float, 12>{1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, static_cast<float>(scale),
				static_cast<float>(a2 - scale * a)};
		}

		double MillisecondsSince(std::chrono::steady_clock::time_point start)
		{
			return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		}

		struct NearInserts
		{
			std::shared_ptr<const world::ChunkSnapshot> of;
			std::vector<Placement> placements;
			std::set<std::string, std::less<>> maps;
			/// Each by its map and origin
			std::set<std::pair<std::string, std::tuple<double, double, double>>> placed;
		};

		/// A BSP-insert map read and meshed off the main thread, for the main thread to make its graphics from
		struct PreparedInsert
		{
			std::string map;
			std::filesystem::path path;
			std::optional<world::ChunkKey> chunk;
			std::shared_ptr<gmxbsp::Map> bsp;
			std::shared_ptr<const world::MapAdditions> additions;
			std::shared_ptr<const world::TriangleMesh> triangles;
			std::optional<world::BspInsertMesh> mesh;
			std::shared_ptr<const world::ModelLighting> lighting;
			std::vector<world::BspInsertWater> water;
			bool hdr = false;
			/// Why it can't be drawn. Empty when it can
			std::string error;
		};

		struct InsertRequest
		{
			std::string map;
			std::filesystem::path path;
			std::optional<world::ChunkKey> chunk;
			bool hdr = false;
			double skirt = 0.0;
			double grid = 0.0;
		};

		PreparedInsert PrepareInsert(const InsertRequest& request);

		/// Reads and meshes BSP-inserts on a worker thread, in the order asked
		class InsertLoader
		{
		public:
			InsertLoader() : worker_([this](std::stop_token stop) { Work(stop); }) {}

			~InsertLoader()
			{
				worker_.request_stop();
				wake_.notify_all();
			}

			void Ask(InsertRequest request)
			{
				{
					std::scoped_lock lock(mutex_);
					asked_.insert(request.map);
					waiting_.push_back(std::move(request));
				}
				wake_.notify_all();
			}

			/// Asked for and not taken yet
			bool Asked(std::string_view map)
			{
				std::scoped_lock lock(mutex_);
				return asked_.contains(map);
			}

			std::vector<PreparedInsert> Take()
			{
				std::scoped_lock lock(mutex_);
				for (const auto& ready : ready_)
					asked_.erase(ready.map);
				return std::exchange(ready_, {});
			}

		private:
			void Work(std::stop_token stop)
			{
				SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
				for (;;)
				{
					InsertRequest request;
					{
						std::unique_lock lock(mutex_);
						wake_.wait(lock, [&] { return stop.stop_requested() || !waiting_.empty(); });
						if (stop.stop_requested())
							return;
						request = std::move(waiting_.front());
						waiting_.pop_front();
					}
					auto prepared = PrepareInsert(request);
					std::scoped_lock lock(mutex_);
					ready_.push_back(std::move(prepared));
				}
			}

			std::mutex mutex_;
			std::condition_variable wake_;
			std::deque<InsertRequest> waiting_;
			std::vector<PreparedInsert> ready_;
			std::set<std::string, std::less<>> asked_;
			std::jthread worker_;
		};

		struct State
		{
			Stats stats;
			bool hidden = false;
			void* materials = nullptr;
			void* hardware = nullptr;
			std::shared_ptr<const world::World> world;
			std::map<std::string, BspInsertGraphics, std::less<>> maps;
			std::shared_ptr<const world::ChunkSnapshot> snapshot;
			/// Chunks generated for lighting their neighbours
			std::shared_ptr<world::ChunkCache> chunkCache;
			std::shared_ptr<RelightAreas> relightAreas;
			/// The far cells made, wanted or standing in for wanted ones
			std::map<world::FarKey, FarCell> farCells;
			std::vector<world::FarKey> farWanted;
			std::vector<world::FarKey> farDrawn;
			std::unique_ptr<world::FarCellMaker> farMaker;
			/// The loaded chunks' BSP-inserts, made again when the chunks or their graphics change
			NearInserts closeBy;
			/// Counts changes to the maps' model lighting
			std::uint64_t lightingVersion = 0;
			std::unique_ptr<InsertLoader> loader;
			/// Read and meshed, their graphics not made yet
			std::deque<PreparedInsert> prepared;
			/// A BSP-insert's graphics were made since far cells were last cut
			bool insertsChanged = false;
			/// The far cell the viewer was in when they were last updated
			std::optional<world::ChunkKey> farCentre;
			int uploads = 0;
			std::set<std::string, std::less<>> failed;
			std::vector<Placement> placements;
			/// The placements' water up close
			std::vector<PlacedWater> water;
			std::optional<BspInsertPreview> preview;
			std::optional<Placement> ghost;
			void* ghostMaterial = nullptr;
			/// GMX_World's copies of materials, by the material's name. Kept while the game runs
			std::map<std::string, void*, std::less<>> worldMaterials;
			/// gmx.dll is a shader DLL, so GMX_World draws BSP-inserts
			bool worldShader = false;
			/// gmx.sky's, over the world's own until the map changes, and how often it has changed
			std::optional<world::SkyKeys> skyOverride;
			int skyChanges = 0;
			int skyChangesSeen = 0;
			/// The sun drawn over relit lightmaps that leave it out, unless -gmx_baked_sun
			bool sunApart = false;
			SunShadowPass sun;
			/// The main view hasn't drawn the sun's tiles this frame yet
			bool sunDue = false;
			/// SunApartParameter as last set while drawing, -1 for not yet
			int sunParameter = -1;
			/// The way models' shadows were last set to fall: the world's sun's, the engine's default off a world
			std::optional<math::Vector3d> shadowDirection;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// The sky lighting the world: gmx.sky's or the map's own
		std::optional<world::SkyLight> SkyOf(const State& state, const world::World& world, bool hdr)
		{
			if (state.skyOverride)
				return world::SkyLightOf(*state.skyOverride);
			return hdr ? world.skyHdr : world.skyLdr;
		}

		/// BeginRender and EndRender around what's done with it
		class RenderContext
		{
		public:
			explicit RenderContext(void* materials)
				: context_(Virtual<void* (*)(void*)>(materials, GetRenderContextSlot)(materials))
			{
				if (context_)
					Virtual<void (*)(void*)>(context_, BeginRenderSlot)(context_);
			}
			~RenderContext()
			{
				if (context_)
					Virtual<void (*)(void*)>(context_, EndRenderSlot)(context_);
			}
			RenderContext(const RenderContext&) = delete;
			RenderContext& operator=(const RenderContext&) = delete;

			void* operator*() const { return context_; }
			explicit operator bool() const { return context_ != nullptr; }

		private:
			void* context_;
		};

		std::uint16_t Half(float value)
		{
			auto bits = std::bit_cast<std::uint32_t>(value);
			std::uint32_t sign = (bits >> 16) & 0x8000;
			int exponent = static_cast<int>((bits >> 23) & 0xff) - 127 + 15;
			std::uint32_t mantissa = bits & 0x7fffff;
			if (exponent <= 0)
				return static_cast<std::uint16_t>(sign);
			if (exponent >= 31)
				return static_cast<std::uint16_t>(sign | 0x7bff);
			return static_cast<std::uint16_t>(sign | (exponent << 10) | (mantissa >> 13));
		}

		/// lineartovertex: linear light to gamma 2.2, halved for overbright 2, at most 1 (BuildGammaTable)
		float LinearToVertexLight(float linear)
		{
			auto index = std::clamp(static_cast<int>(std::lround(linear * 1024.0f)), 0, 4095);
			return std::min(std::pow(index / 1024.0f, 1.0f / 2.2f) * 0.5f, 1.0f);
		}

		std::byte LightmapByte(float value)
		{
			return static_cast<std::byte>(std::clamp(static_cast<int>(std::lround(value * 255.0f)), 0, 255));
		}

		/// The colour clamped to 1 at its brightest channel, and to 0
		void ColorClamp(math::Vector3f& color)
		{
			float brightest = std::max({color.x, color.y, color.z});
			if (brightest > 1.0f)
				color = {color.x / brightest, color.y / brightest, color.z / brightest};
			color = {std::max(color.x, 0.0f), std::max(color.y, 0.0f), std::max(color.z, 0.0f)};
		}

		/// A bumped luxel's four LDR texels, as the material system writes them (LinearToBumpedLightmap,
		/// materialsystem.dll 0x18002ae90 in 2026.09.17): the flat one gamma encoded, the three bump ones scaled so
		/// their average is the flat one's, a too bright one giving half its excess to each of the others
		void LinearToBumpedLightmap(const math::Vector3f& flat, std::array<math::Vector3f, 3> bumps, std::array<std::byte*, 4> out)
		{
			math::Vector3f goal{LinearToVertexLight(flat.x), LinearToVertexLight(flat.y), LinearToVertexLight(flat.z)};
			math::Vector3f average{(bumps[0].x + bumps[1].x + bumps[2].x) / 3.0f, (bumps[0].y + bumps[1].y + bumps[2].y) / 3.0f,
				(bumps[0].z + bumps[1].z + bumps[2].z) / 3.0f};
			auto scale = [](float g, float a) { return a != 0.0f ? g / a : 0.0f; };
			math::Vector3f correction{scale(goal.x, average.x), scale(goal.y, average.y), scale(goal.z, average.z)};
			for (auto& bump : bumps)
				bump = {bump.x * correction.x, bump.y * correction.y, bump.z * correction.z};

			// ColorClampBumped: brightest first
			auto brightest = [](const math::Vector3f& c) { return std::max({c.x, c.y, c.z}); };
			float maxs[3] = {brightest(bumps[0]), brightest(bumps[1]), brightest(bumps[2])};
			std::array<int, 3> order{0, 1, 2};
			// vrad's order of tests: the last that holds wins a tie
			for (auto [a, b, c] : {std::array{0, 1, 2}, std::array{0, 2, 1}, std::array{1, 0, 2}, std::array{1, 2, 0}, std::array{2, 0, 1},
					 std::array{2, 1, 0}})
			{
				if (maxs[a] >= maxs[b] && maxs[b] >= maxs[c])
					order = {a, b, c};
			}
			for (int i = 0; i < 3; ++i)
			{
				auto& color = bumps[order[i]];
				float max = brightest(color);
				if (max <= 1.0f)
					continue;
				float factor = (max - 1.0f) / max;
				math::Vector3f excess{color.x * factor, color.y * factor, color.z * factor};
				color = {color.x - excess.x, color.y - excess.y, color.z - excess.z};
				for (int other : {order[(i + 1) % 3], order[(i + 2) % 3]})
					bumps[other] = {bumps[other].x + excess.x * 0.5f, bumps[other].y + excess.y * 0.5f, bumps[other].z + excess.z * 0.5f};
			}
			for (auto& bump : bumps)
				ColorClamp(bump);

			out[0][0] = LightmapByte(goal.x);
			out[0][1] = LightmapByte(goal.y);
			out[0][2] = LightmapByte(goal.z);
			for (int b = 0; b < 3; ++b)
			{
				out[b + 1][0] = LightmapByte(bumps[b].x);
				out[b + 1][1] = LightmapByte(bumps[b].y);
				out[b + 1][2] = LightmapByte(bumps[b].z);
			}
		}

		/// The page as the engine fills its own: LDR through lineartolightmap (gamma 2.2, overbright 2) and bumped luxels
		/// through LinearToBumpedLightmap, HDR integer scaled by 1/16, HDR float as it is, bumped HDR luxels rescaled
		std::vector<std::byte> PageBits(const world::LightmapPage& page, int hdrType, int& format)
		{
			std::vector<std::byte> bits;
			if (hdrType == 0)
			{
				format = Rgba8888;
				bits.resize(page.texels.size() * 4);
				for (std::size_t i = 0; i < page.texels.size(); ++i)
				{
					const auto& texel = page.texels[i];
					bits[i * 4 + 0] = LightmapByte(LinearToVertexLight(texel.x));
					bits[i * 4 + 1] = LightmapByte(LinearToVertexLight(texel.y));
					bits[i * 4 + 2] = LightmapByte(LinearToVertexLight(texel.z));
					bits[i * 4 + 3] = std::byte{255};
				}
				for (const auto& block : page.bumped)
				{
					for (int y = 0; y < block.height; ++y)
						for (int x = 0; x < block.width; ++x)
						{
							auto at = [&](int map) {
								return static_cast<std::size_t>(block.y + y) * static_cast<std::size_t>(page.width) +
									static_cast<std::size_t>(block.x + map * block.width + x);
							};
							LinearToBumpedLightmap(page.texels[at(0)], {page.texels[at(1)], page.texels[at(2)], page.texels[at(3)]},
								{&bits[at(0) * 4], &bits[at(1) * 4], &bits[at(2) * 4], &bits[at(3) * 4]});
						}
				}
				return bits;
			}
			// HDR bumped luxels: the three bump texels scaled so their average is the flat one (materialsystem.dll 0x180029a90
			// and 0x180029080 in 2026.09.17)
			auto texels = page.texels;
			for (const auto& block : page.bumped)
			{
				for (int y = 0; y < block.height; ++y)
					for (int x = 0; x < block.width; ++x)
					{
						auto at = [&](int map) {
							return static_cast<std::size_t>(block.y + y) * static_cast<std::size_t>(page.width) +
								static_cast<std::size_t>(block.x + map * block.width + x);
						};
						const auto& flat = texels[at(0)];
						auto& b1 = texels[at(1)];
						auto& b2 = texels[at(2)];
						auto& b3 = texels[at(3)];
						auto scale = [](float f, float sum) { return sum != 0.0f ? f / (sum / 3.0f) : 0.0f; };
						math::Vector3f correction{scale(flat.x, b1.x + b2.x + b3.x), scale(flat.y, b1.y + b2.y + b3.y),
							scale(flat.z, b1.z + b2.z + b3.z)};
						for (auto* bump : {&b1, &b2, &b3})
							*bump = {bump->x * correction.x, bump->y * correction.y, bump->z * correction.z};
					}
			}
			bits.resize(texels.size() * 8);
			auto* out = reinterpret_cast<std::uint16_t*>(bits.data());
			if (hdrType == 1)
			{
				format = Rgba16161616;
				// x 4096, truncated (0x18003b720)
				auto encode = [](float linear) {
					return static_cast<std::uint16_t>(std::max(std::min(linear * 4096.0f, 65535.0f), 0.0f));
				};
				for (std::size_t i = 0; i < texels.size(); ++i)
				{
					const auto& texel = texels[i];
					out[i * 4 + 0] = encode(texel.x);
					out[i * 4 + 1] = encode(texel.y);
					out[i * 4 + 2] = encode(texel.z);
					out[i * 4 + 3] = 65535;
				}
				return bits;
			}
			format = Rgba16161616F;
			for (std::size_t i = 0; i < texels.size(); ++i)
			{
				const auto& texel = texels[i];
				out[i * 4 + 0] = Half(texel.x);
				out[i * 4 + 1] = Half(texel.y);
				out[i * 4 + 2] = Half(texel.z);
				out[i * 4 + 3] = Half(1.0f);
			}
			return bits;
		}

		void Put(std::byte* base, std::ptrdiff_t offset, const void* value, std::size_t size)
		{
			std::memcpy(base + offset, value, size);
		}

		/// A batch into a static mesh in the material's own vertex format
		void* MakeMesh(void* context, void* material, const world::BspInsertBatch& batch)
		{
			// the mapping size precaches the material, which its vertex format needs
			float width = static_cast<float>(std::max(1, Virtual<int (*)(void*)>(material, MappingWidthSlot)(material)));
			float height = static_cast<float>(std::max(1, Virtual<int (*)(void*)>(material, MappingHeightSlot)(material)));
			auto format = Virtual<std::uint64_t (*)(void*)>(material, VertexFormatSlot)(material) & ~CompressedVertices;
			if (!(format & VertexPosition))
				return nullptr;
			auto* mesh = Virtual<void* (*)(void*, std::uint64_t, const char*, void*)>(context, CreateStaticMeshSlot)(context, format,
				"World Verts", material);
			if (!mesh)
				return nullptr;
			auto vertices = static_cast<int>(batch.vertices.size());
			auto indices = static_cast<int>(batch.indices.size());
			alignas(16) std::byte desc[DescSize]{};
			Virtual<void (*)(void*, int, int, void*)>(mesh, LockMeshSlot)(mesh, vertices, indices, desc);

			// a missing attribute has stride 0 and points at a scratch buffer
			auto attribute = [&](std::ptrdiff_t sizeAt, std::ptrdiff_t pointerAt, int vertex) -> std::byte* {
				auto stride = Get<int>(desc, sizeAt);
				auto* pointer = Get<std::byte*>(desc, pointerAt);
				return stride > 0 && pointer ? pointer + static_cast<std::ptrdiff_t>(vertex) * stride : nullptr;
			};
			for (int v = 0; v < vertices; ++v)
			{
				const auto& vertex = batch.vertices[static_cast<std::size_t>(v)];
				if (auto* at = attribute(DescPositionSize, DescPosition, v))
					std::memcpy(at, &vertex.position, sizeof(vertex.position));
				if (auto* at = attribute(DescNormalSize, DescNormal, v))
					std::memcpy(at, &vertex.normal, sizeof(vertex.normal));
				if (auto* at = attribute(DescColorSize, DescColor, v))
					std::memcpy(at, &vertex.color, sizeof(vertex.color));
				if (auto* at = attribute(DescSpecularSize, DescSpecular, v))
					std::memcpy(at, &vertex.specular, sizeof(vertex.specular));
				float base[2] = {vertex.base[0] / width, vertex.base[1] / height};
				float bump[2] = {vertex.bumpOffset, 0.0f};
				const float* coords[3] = {base, vertex.lightmap, bump};
				for (int i = 0; i < 3; ++i)
				{
					if (auto* at = attribute(DescTexCoordSize + i * 4, DescTexCoord + i * 8, v))
						std::memcpy(at, coords[i], sizeof(float) * 2);
				}
				if (auto* at = attribute(DescTangentSSize, DescTangentS, v))
					std::memcpy(at, &vertex.tangentS, sizeof(vertex.tangentS));
				if (auto* at = attribute(DescTangentTSize, DescTangentT, v))
					std::memcpy(at, &vertex.tangentT, sizeof(vertex.tangentT));
			}
			auto first = Get<int>(desc, DescFirstVertex);
			auto* out = Get<std::uint16_t*>(desc, DescIndices);
			auto indexStride = static_cast<int>(Get<std::uint8_t>(desc, DescIndexSize));
			for (int i = 0; out && indexStride > 0 && i < indices; ++i)
				out[i * indexStride] = static_cast<std::uint16_t>(batch.indices[static_cast<std::size_t>(i)] + first);
			Virtual<void (*)(void*, int, int, void*)>(mesh, UnlockMeshSlot)(mesh, vertices, indices, desc);
			return mesh;
		}

		void Release(State& state, Graphics& graphics)
		{
			RenderContext context(state.materials);
			for (auto& batch : graphics.batches)
			{
				if (batch.mesh && context)
					Virtual<void (*)(void*, void*)>(*context, DestroyStaticMeshSlot)(*context, batch.mesh);
				Virtual<void (*)(void*)>(batch.material, MaterialReleaseSlot)(batch.material);
			}
			for (auto* page : graphics.pages)
				Virtual<void (*)(void*)>(page, TextureReleaseSlot)(page);
			graphics.batches.clear();
			graphics.pages.clear();
		}

		int HdrType(const State& state)
		{
			return state.hardware ? Virtual<int (*)(void*)>(state.hardware, GetHdrTypeSlot)(state.hardware) : 0;
		}

		/// A lightmap page texture made through the material system, with a reference held. Null if it can't be
		void* MakePage(State& state, const world::LightmapPage& page, int hdrType)
		{
			int format = Rgba8888;
			auto bits = PageBits(page, hdrType, format);
			// every page its own name: one of the same name is found instead of made
			auto name = std::format("gmx/lightmaps/{}", state.uploads++);
			int flags = TextureFlags | (hdrType == 0 ? SrgbFlag : 0);
			auto* texture = Virtual<void* (*)(void*, const char*, const char*, int, int, int, int, int, std::byte*, int)>(state.materials,
				CreateTextureFromBitsSlot)(state.materials, name.c_str(), "Lightmaps", page.width, page.height, 1, format,
				static_cast<int>(bits.size()), bits.data(), flags);
			if (texture)
				Virtual<void (*)(void*)>(texture, TextureAddRefSlot)(texture);
			return texture;
		}

		/// Props' shapes for their shadows: each model's least detailed level, loaded once. The relighters' threads share it
		class PropShapeCache
		{
		public:
			const world::TriangleMesh* Of(std::string_view model)
			{
				std::scoped_lock lock(mutex_);
				auto [at, added] = shapes_.try_emplace(std::string(model));
				if (added)
					at->second = Load(at->first);
				return at->second ? &*at->second : nullptr;
			}

		private:
			static std::optional<world::TriangleMesh> Load(const std::string& model)
			{
				auto base = Normalized(model);
				if (base.ends_with(".mdl"))
					base.resize(base.size() - 4);
				auto mdl = ReadGameFile(base + ".mdl");
				auto vvd = ReadGameFile(base + ".vvd");
				auto vtx = ReadGameFile(base + ".dx90.vtx");
				if (!mdl || !vvd || !vtx)
					return std::nullopt;
				auto studio = world::ParseStudioModel(*mdl, *vvd, *vtx);
				if (!studio)
					return std::nullopt;
				int coarsest = 0;
				for (std::size_t lod = 0; lod < studio->switchPoints.size(); ++lod)
				{
					if (studio->switchPoints[lod] >= 0.0f)
						coarsest = static_cast<int>(lod);
				}
				if (coarsest > 0)
				{
					if (auto coarse = world::ParseStudioModel(*mdl, *vvd, *vtx, coarsest))
						studio = std::move(coarse);
				}
				world::TriangleMesh shape;
				auto material = shape.Material("prop");
				for (const auto& mesh : studio->meshes)
				{
					auto first = static_cast<std::uint32_t>(shape.vertices.size());
					for (const auto& vertex : mesh.vertices)
						shape.vertices.push_back({math::Vector3d(vertex.position), {0.0, 0.0}});
					for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
						shape.triangles.push_back({{first + mesh.indices[i], first + mesh.indices[i + 1], first + mesh.indices[i + 2]}, material});
				}
				return shape;
			}

			std::mutex mutex_;
			std::map<std::string, std::optional<world::TriangleMesh>, std::less<>> shapes_;
		};

		PropShapeCache& PropShapes()
		{
			static PropShapeCache cache;
			return cache;
		}

		/// Materials by lower case name
		using SunKeptMaterials = std::set<std::string, std::less<>>;

		bool SameName(std::string_view a, std::string_view b)
		{
			return std::ranges::equal(a, b, [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) ==
				std::tolower(static_cast<unsigned char>(y)); });
		}

		std::string_view ShaderOf(void* material)
		{
			const char* shader = Virtual<const char* (*)(void*)>(material, ShaderNameSlot)(material);
			return shader ? std::string_view(shader) : std::string_view();
		}

		constexpr std::string_view WorldShader = "GMX_World";

		/// Whether the material's shader draws the sun over its lightmap
		bool DrawsSun(void* material)
		{
			return SameName(ShaderOf(material), WorldShader);
		}

		/// The material a BSP-insert's batch is drawn with: a copy on GMX_World of one whose shader it draws, made the first
		/// time, else the material itself. Null for none
		void* WorldMaterial(State& state, const std::string& name)
		{
			auto* material = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(state.materials, FindMaterialSlot)(
				state.materials, name.c_str(), "World textures", true, nullptr);
			const auto& keyValues = WorldMaterialKeyValues();
			if (!material || !state.worldShader || !keyValues.make)
				return material;
			if (auto found = state.worldMaterials.find(name); found != state.worldMaterials.end())
				return found->second ? found->second : material;

			// the mapping size precaches it, and its vars with it
			Virtual<int (*)(void*)>(material, MappingWidthSlot)(material);
			auto shader = ShaderOf(material);
			bool drawn = SameName(shader, "LightmappedGeneric") || SameName(shader, "WorldVertexTransition") ||
				SameName(shader, "Lightmapped_4WayBlend");
			void* copy = nullptr;
			if (drawn && !Virtual<bool (*)(void*)>(material, HasProxySlot)(material))
			{
				// its vars as a VMT would give them, but for its flags and matrices
				auto* vmt = keyValues.make();
				auto count = Virtual<int (*)(void*)>(material, ShaderParamCountSlot)(material);
				auto** vars = Virtual<void** (*)(void*)>(material, ShaderParamsSlot)(material);
				std::vector<void*> matrices;
				for (int i = 0; vars && i < count; ++i)
				{
					auto* var = vars[i];
					if (!var || !Virtual<bool (*)(void*)>(var, VarIsDefinedSlot)(var))
						continue;
					std::string_view varName = Virtual<const char* (*)(void*)>(var, VarNameSlot)(var);
					if (varName.starts_with("$flags"))
						continue;
					if (varName.ends_with("transform"))
					{
						matrices.push_back(var);
						continue;
					}
					const char* value = Virtual<const char* (*)(void*)>(var, VarStringSlot)(var);
					if (value)
						keyValues.set(vmt, varName.data(), value);
				}
				auto copyName = std::format("gmx_world/{}", name);
				copy = Virtual<void* (*)(void*, const char*, void*)>(state.materials, CreateMaterialSlot)(state.materials, copyName.c_str(), vmt);
				if (copy)
				{
					Virtual<int (*)(void*)>(copy, MappingWidthSlot)(copy);
					for (auto* var : matrices)
					{
						bool found = false;
						const char* varName = Virtual<const char* (*)(void*)>(var, VarNameSlot)(var);
						if (auto* to = Virtual<void* (*)(void*, const char*, bool*, bool)>(copy, FindVarSlot)(copy, varName, &found, false))
							Virtual<void (*)(void*, void*)>(to, VarCopyFromSlot)(to, var);
					}
					for (int bit = 0; bit < 32; ++bit)
					{
						auto flag = 1 << bit;
						if (Virtual<bool (*)(void*, int)>(material, GetVarFlagSlot)(material, flag))
							Virtual<void (*)(void*, int, bool)>(copy, SetVarFlagSlot)(copy, flag, true);
					}
					Virtual<void (*)(void*)>(copy, RecomputeSnapshotsSlot)(copy);
				}
			}
			if (copy)
			{
				if (DrawsSun(copy))
					Virtual<void (*)(void*)>(copy, MaterialAddRefSlot)(copy);
				else
				{
					Log::Warning("material {}: its GMX_World copy has shader {}", name, ShaderOf(copy));
					copy = nullptr;
				}
			}
			state.worldMaterials.emplace(name, copy);
			return copy ? copy : material;
		}

		/// Starts lighting the map again under the world's sky. Even under its own sky: its bake may lack the bounced light
		/// the relighter adds, and its edges looked out at walls the world doesn't have
		/// A generated chunk's is lit among what the chunks around it make
		/// The props at propPoints are lit from lighting with its samples relit, their lights traced through the map
		/// sunKept's materials keep the sun in their lightmaps
		std::shared_ptr<RelightJob> StartRelight(const State& state, const std::string& map, std::shared_ptr<gmxbsp::Map> bsp,
			world::BspInsertMesh mesh, std::vector<bool> opaque, bool hdr, std::vector<math::Vector3d> probes,
			std::shared_ptr<const world::TriangleMesh> triangles, std::optional<world::ChunkKey> chunk,
			std::shared_ptr<const world::ModelLighting> lighting, std::vector<math::Vector3d> propPoints,
			std::shared_ptr<const SunKeptMaterials> sunKept)
		{
			if (!state.world)
				return nullptr;
			auto worldSky = SkyOf(state, *state.world, hdr);
			if (!worldSky)
				return nullptr;
			if (!world::RayTracingAvailable())
			{
				Log::Warning("insert {}: not relit: embree4.dll can't be loaded, so it keeps its own bake", map);
				return nullptr;
			}
			// the relighter keeps the pages' shapes and the lightmaps' places; the triangles stay for the far mesh
			for (auto& page : mesh.pages)
				page.texels.clear();
			auto job = std::make_shared<RelightJob>();
			if (chunk)
			{
				auto bounds = world::ChunkBounds(*chunk, state.world->chunkSize);
				job->at = (bounds.min + bounds.max) * 0.5;
			}
			struct Work
			{
				std::shared_ptr<gmxbsp::Map> bsp;
				world::BspInsertMesh mesh;
				std::vector<bool> opaque;
				world::SkyLight sky;
				bool hdr = false;
				std::vector<math::Vector3d> probes;
				std::shared_ptr<const world::TriangleMesh> triangles;
				std::optional<world::ChunkKey> chunk;
				std::shared_ptr<const world::World> layers;
				std::shared_ptr<world::ChunkCache> chunks;
				std::shared_ptr<RelightAreas> areas;
				std::shared_ptr<const world::ModelLighting> lighting;
				std::vector<math::Vector3d> propPoints;
				std::unique_ptr<world::BspInsertRelighter> relighter;
				bool sunApart = false;
				std::shared_ptr<const SunKeptMaterials> sunKept;
				std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
			};
			auto work = std::make_shared<Work>(Work{std::move(bsp), std::move(mesh), std::move(opaque), *worldSky, hdr, std::move(probes),
				std::move(triangles), chunk, state.world, state.chunkCache, state.relightAreas, std::move(lighting), std::move(propPoints), nullptr,
				state.sunApart, std::move(sunKept)});
			int threads = std::max(1, LightThreads() / RelightQueue::Workers);
			job->run = [job = job.get(), work, map, threads](int pass) {
				auto below = [] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); };
				auto& w = *work;
				auto began = std::chrono::steady_clock::now();
				if (!w.relighter)
				{
					auto shapes = [](std::string_view model) { return PropShapes().Of(model); };
					if (w.chunk && w.areas)
					{
						auto key = RelightAreas::AreaOf(*w.chunk);
						auto area = w.areas->Of(key);
						std::call_once(area->made, [&] {
							world::ChunkKey low{key.x * AreaChunks - 1, key.y * AreaChunks - 1, key.z - 1};
							world::ChunkKey high{key.x * AreaChunks + AreaChunks, key.y * AreaChunks + AreaChunks, key.z + 1};
							area->origin = world::ChunkBounds({key.x * AreaChunks, key.y * AreaChunks, key.z}, w.layers->chunkSize).min;
							world::TriangleMesh props;
							area->solid = world::BlockOf(*w.layers, low, high, area->origin, shapes, &props, w.chunks.get(), &area->ranges);
							area->scene = world::RelightScene::Of(*w.bsp, area->solid, &props);
						});
						auto own = area->ranges.find(*w.chunk);
						w.relighter = std::make_unique<world::BspInsertRelighter>(*w.bsp, w.mesh, w.hdr, w.triangles.get(), area->scene,
							world::ChunkBounds(*w.chunk, w.layers->chunkSize).min - area->origin, &area->solid,
							own != area->ranges.end() ? own->second : std::pair<std::size_t, std::size_t>{});
					}
					else
					{
						auto propShadows = world::StaticPropShadows(*w.bsp, shapes);
						w.relighter = std::make_unique<world::BspInsertRelighter>(*w.bsp, w.mesh, w.hdr, w.triangles.get(), nullptr, &propShadows);
					}
					w.relighter->UseGpu(!platform::HasLaunchOption(CpuLightOption), GpuLightShare);
					if (w.sunKept && !w.sunKept->empty())
						w.relighter->KeepSun([&](std::string_view material) { return w.sunKept->contains(material); });
				}
				auto quality = world::FineRelight;
				quality.sun = !w.sunApart;
				auto lit = w.relighter->Light(w.sky, quality, threads, job->stop, w.probes, below);
				if (!lit)
					return false;
				// far away it's coloured by the same light, the sun in it
				for (std::size_t i = 0; i < w.mesh.pages.size() && i < lit->pages.size(); ++i)
				{
					auto& texels = w.mesh.pages[i].texels;
					texels = lit->pages[i].texels;
					if (i < lit->sun.size() && lit->sun[i].texels.size() == texels.size())
					{
						for (std::size_t t = 0; t < texels.size(); ++t)
						{
							const auto& sun = lit->sun[i].texels[t];
							texels[t] = {texels[t].x + sun.x, texels[t].y + sun.y, texels[t].z + sun.z};
						}
					}
				}
				bool sunApart = !lit->sun.empty();
				lit->sun.clear();
				auto distant = world::FarMeshOf(w.mesh, w.opaque, DistantMaterial);
				for (auto& page : w.mesh.pages)
					page.texels.clear();
				std::vector<world::ModelLightState> props;
				if (w.lighting && !w.propPoints.empty())
				{
					auto relit = lit->probes.empty() ? *w.lighting : w.lighting->WithSamples(lit->probes);
					auto sun = SunOf(w.sky);
					// what each point asks about, answered all together, then lit with the answers
					std::vector<std::pair<int, math::Vector3d>> asks;
					std::vector<std::size_t> asksFrom{0};
					for (const auto& point : w.propPoints)
					{
						world::LightModel(relit, point, sun, [&](int light, const math::Vector3d& at) {
							asks.emplace_back(light, at);
							return true;
						});
						asksFrom.push_back(asks.size());
					}
					auto answers = w.relighter->Reaches(relit, sun.direction, asks);
					props.reserve(w.propPoints.size());
					for (std::size_t k = 0; k < w.propPoints.size(); ++k)
					{
						props.push_back(world::LightModel(relit, w.propPoints[k], sun, [&](int light, const math::Vector3d& at) {
							for (auto i = asksFrom[k]; i < asksFrom[k + 1]; ++i)
							{
								if (asks[i].first == light)
									return answers[i] != 0;
							}
							return w.relighter->Reaches(relit, sun.direction, light, at);
						}));
					}
				}
				Log::Info("insert {}: relit, pass {}, {} luxels, in {:.2f} s, {:.1f} s after it was asked for", map, pass + 1,
					w.relighter->Luxels(), std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(),
					std::chrono::duration<double>(std::chrono::steady_clock::now() - w.start).count());
				// its scene and the GPU's copy of it go with it
				if (pass + 1 >= RelightPasses)
					w.relighter.reset();
				std::scoped_lock lock(job->mutex);
				job->ready = RelitPass{std::move(*lit), std::move(distant), std::move(props), pass + 1, sunApart};
				return true;
			};
			if (job->passes < RelightPasses)
				Relights().Add(job);
			return job;
		}

		/// reuse's pages are taken instead of new ones when they're the same sizes: making a page stalls the frame
		std::expected<std::shared_ptr<Graphics>, std::string> Upload(State& state, const world::BspInsertMesh& mesh, int& translucent,
			const Graphics* reuse = nullptr);

		/// Swaps in a map's pages, model lighting and far mesh from its latest finished relight pass
		void TakeRelit(State& state, BspInsertGraphics& graphics)
		{
			if (!graphics.relight || !graphics.full)
				return;
			std::optional<RelitPass> relit;
			{
				std::scoped_lock lock(graphics.relight->mutex);
				relit.swap(graphics.relight->ready);
			}
			if (!relit)
				return;
			int hdrType = HdrType(state);
			auto& pages = graphics.full->pages;
			for (std::size_t i = 0; i < pages.size() && i < relit->lit.pages.size(); ++i)
			{
				auto* texture = MakePage(state, relit->lit.pages[i], hdrType);
				if (!texture)
					continue;
				Virtual<void (*)(void*)>(pages[i], TextureReleaseSlot)(pages[i]);
				pages[i] = texture;
			}
			graphics.full->sunApart = relit->sunApart;
			if (graphics.lighting && !relit->lit.probes.empty())
			{
				graphics.lighting = std::make_shared<const world::ModelLighting>(graphics.lighting->WithSamples(relit->lit.probes));
				++state.lightingVersion;
				if (graphics.props && !relit->props.empty())
					graphics.props = Relit(*graphics.props, relit->props);
			}
			int unused = 0;
			if (auto distant = Upload(state, relit->distant, unused))
			{
				if (graphics.distant)
					Release(state, *graphics.distant);
				graphics.distant = std::move(*distant);
			}
		}

		/// A mesh's pages and batches made through the material system
		std::expected<std::shared_ptr<Graphics>, std::string> Upload(State& state, const world::BspInsertMesh& mesh, int& translucent,
			const Graphics* reuse)
		{
			int hdrType = HdrType(state);
			auto graphics = std::make_shared<Graphics>();
			RenderContext context(state.materials);
			if (!context)
				return std::unexpected("no render context");
			bool reusable = reuse && reuse->pages.size() == mesh.pages.size();
			for (std::size_t i = 0; reusable && i < mesh.pages.size(); ++i)
				reusable = reuse->pageSizes[i] == std::pair{mesh.pages[i].width, mesh.pages[i].height};
			for (std::size_t i = 0; i < mesh.pages.size(); ++i)
			{
				graphics->pageSizes.emplace_back(mesh.pages[i].width, mesh.pages[i].height);
				if (reusable)
				{
					Virtual<void (*)(void*)>(reuse->pages[i], TextureAddRefSlot)(reuse->pages[i]);
					graphics->pages.push_back(reuse->pages[i]);
					continue;
				}
				auto* texture = MakePage(state, mesh.pages[i], hdrType);
				if (!texture)
				{
					Release(state, *graphics);
					return std::unexpected(std::format("lightmap page {} wasn't made", i));
				}
				graphics->pages.push_back(texture);
			}
			graphics->sunApart = reusable && reuse->sunApart;

			translucent = 0;
			for (const auto& batch : mesh.batches)
			{
				auto* material = WorldMaterial(state, batch.material);
				if (!material)
					continue;
				Virtual<void (*)(void*)>(material, MaterialAddRefSlot)(material);
				auto* made = MakeMesh(*context, material, batch);
				Batch drawn{material, made, batch.page};
				drawn.translucent = Virtual<bool (*)(void*)>(material, IsTranslucentSlot)(material);
				drawn.water = batch.water;
				translucent += drawn.translucent ? 1 : 0;
				if (!batch.vertices.empty())
				{
					drawn.mins = drawn.maxs = batch.vertices.front().position;
					for (const auto& vertex : batch.vertices)
					{
						drawn.mins = {std::min(drawn.mins.x, vertex.position.x), std::min(drawn.mins.y, vertex.position.y),
							std::min(drawn.mins.z, vertex.position.z)};
						drawn.maxs = {std::max(drawn.maxs.x, vertex.position.x), std::max(drawn.maxs.y, vertex.position.y),
							std::max(drawn.maxs.z, vertex.position.z)};
					}
				}
				graphics->batches.push_back(drawn);
			}
			return graphics;
		}

		void Release(State& state, BspInsertGraphics& graphics)
		{
			for (auto* form : {graphics.full.get(), graphics.distant.get()})
			{
				if (form)
					Release(state, *form);
			}
		}

		PreparedInsert PrepareInsert(const InsertRequest& request)
		{
			PreparedInsert out{request.map, request.path, request.chunk};
			out.hdr = request.hdr;
			world::TextureOrigins origins;
			out.bsp = std::make_shared<gmxbsp::Map>();
			auto file = request.path.string();
			if (!gmxbsp::Load(file.c_str(), *out.bsp, &out.error, {.skipUnwidened = true}))
				return out;
			out.additions = world::RegisteredMapAdditions(request.map);
			if (out.additions && !out.additions->mesh.Empty())
				out.triangles = std::shared_ptr<const world::TriangleMesh>(out.additions, &out.additions->mesh);
			auto mesh = world::BuildBspInsertMesh(*out.bsp, {.hdr = request.hdr, .splitClusters = false, .mesh = out.triangles.get(),
				.textureOrigins = &origins, .meshSkirt = request.skirt, .meshSkirtGrid = request.grid});
			if (!mesh)
			{
				out.error = mesh.error();
				return out;
			}
			out.mesh = std::move(*mesh);
			out.lighting = std::make_shared<const world::ModelLighting>(
				world::ModelLighting::FromMap(*out.bsp, request.hdr, world::OldAmbientLighting(request.path, request.hdr)));
			out.water = world::WaterOf(*out.bsp);
			return out;
		}

		/// A prepared map's graphics: what has to be made on the main thread
		std::expected<BspInsertGraphics, std::string> FinishInsert(State& state, PreparedInsert& prepared)
		{
			const auto& map = prepared.map;
			if (!prepared.error.empty())
				return std::unexpected(prepared.error);
			// its materials and the cubemaps they use
			engine::MountBspInsertPakfile(map, prepared.path);
			auto& mesh = *prepared.mesh;
			int translucent = 0;
			auto full = Upload(state, mesh, translucent);
			if (!full)
				return std::unexpected(full.error());

			// from far away, the batches drawn opaque up close
			std::vector<bool> opaque;
			auto sunKept = std::make_shared<SunKeptMaterials>();
			for (const auto& batch : mesh.batches)
			{
				auto* material = WorldMaterial(state, batch.material);
				opaque.push_back(material && !Virtual<bool (*)(void*)>(material, IsTranslucentSlot)(material));
				if (material && !DrawsSun(material))
				{
					auto name = batch.material;
					std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					sunKept->insert(std::move(name));
				}
			}
			if (state.sunApart && !sunKept->empty())
				Log::Info("insert {}: {} materials keep the sun in their lightmaps, as {}", map, sunKept->size(), *sunKept->begin());
			auto farMesh = world::FarMeshOf(mesh, opaque, DistantMaterial);
			int unused = 0;
			auto distant = Upload(state, farMesh, unused);
			if (!distant)
			{
				Release(state, **full);
				return std::unexpected(distant.error());
			}
			Log::Info("insert {}: {} faces in {} meshes ({} translucent), {} lightmap pages of {}x{}, {} meshes from far away", map,
				mesh.faces, (*full)->batches.size(), translucent, (*full)->pages.size(), mesh.pages.empty() ? 0 : mesh.pages[0].width,
				mesh.pages.empty() ? 0 : mesh.pages[0].height, (*distant)->batches.size());
			const auto& bsp = *prepared.bsp;
			std::optional<world::Sun> sun;
			if (auto sky = state.world ? SkyOf(state, *state.world, prepared.hdr) : std::nullopt)
				sun = SunOf(*sky);
			auto props = StaticPropsOf(bsp,
				prepared.additions ? std::span<const world::Prop>(prepared.additions->props) : std::span<const world::Prop>(), *prepared.lighting, sun);
			if (!bsp.staticProps.props.empty())
				Log::Info("insert {}: {} static props of {} models, {} drawn", map, bsp.staticProps.props.size(), bsp.staticProps.names.size(),
					props ? PropCount(*props) : 0);
			auto relight = StartRelight(state, map, prepared.bsp, std::move(mesh), std::move(opaque), prepared.hdr,
				prepared.lighting->SamplePositions(), prepared.triangles, prepared.chunk, prepared.lighting,
				props ? LightingPoints(*props) : std::vector<math::Vector3d>{}, std::move(sunKept));
			return BspInsertGraphics{std::move(*full), std::move(*distant), prepared.lighting, std::move(relight),
				std::move(props), std::move(prepared.water)};
		}

		/// The map's graphics, null until they're made: it's read on a worker thread first, then made a few maps a frame
		/// (FinishInserts). Null too if it can't be
		/// chunk is the generated chunk it is: lit among its neighbours, and skirted where it meets coarser cells
		const BspInsertGraphics* BspInsertOf(State& state, const std::string& map, const std::function<std::expected<std::filesystem::path, std::string>()>& path,
			std::optional<world::ChunkKey> chunk = {})
		{
			if (state.failed.contains(map))
				return nullptr;
			if (auto known = state.maps.find(map); known != state.maps.end())
				return &known->second;
			if (!state.loader)
				state.loader = std::make_unique<InsertLoader>();
			if (state.loader->Asked(map) || std::ranges::any_of(state.prepared, [&](const PreparedInsert& ready) { return ready.map == map; }))
				return nullptr;
			auto file = path();
			if (!file)
			{
				Log::Warning("insert {}: not drawn: {}", map, file.error());
				state.failed.insert(map);
				return nullptr;
			}
			double skirt = chunk && state.world ? SkirtDepth(*state.world, world::FarFinest) : 0.0;
			state.loader->Ask({map, *file, chunk, HdrType(state) != 0, skirt, state.world ? state.world->chunkSize : 0.0});
			return nullptr;
		}

		/// Makes the graphics of maps the loader has read, for up to a few milliseconds: the first lightmap page waits for
		/// the render thread, the rest are quick
		void FinishInserts(State& state)
		{
			if (state.loader)
			{
				for (auto& ready : state.loader->Take())
					state.prepared.push_back(std::move(ready));
			}
			auto start = std::chrono::steady_clock::now();
			while (!state.prepared.empty() && MillisecondsSince(start) < InsertMilliseconds)
			{
				auto prepared = std::move(state.prepared.front());
				state.prepared.pop_front();
				if (state.maps.contains(prepared.map))
					continue;
				auto finished = FinishInsert(state, prepared);
				if (!finished)
				{
					Log::Warning("insert {}: not drawn: {}", prepared.map, finished.error());
					state.failed.insert(prepared.map);
					continue;
				}
				++state.lightingVersion;
				state.maps.emplace(prepared.map, std::move(*finished));
				state.closeBy = {};
				state.insertsChanged = true;
			}
		}

		/// Faces and triangles drawn from origin, lit by the world's sky
		/// water names the materials of water's surfaces among them
		/// reuse as Upload takes it
		std::shared_ptr<Graphics> UploadFaces(State& state, std::span<const world::BrushFace> faces, const world::TriangleMesh& triangles,
			const math::Vector3d& origin, const std::set<std::string, std::less<>>& water = {}, const Graphics* reuse = nullptr)
		{
			if (faces.empty() && triangles.Empty())
				return nullptr;
			auto sky = SkyOf(state, *state.world, HdrType(state) != 0);
			world::TextureOrigins origins;
			auto mesh = world::FaceMesh(faces, origin, sky ? &*sky : nullptr, &triangles,
				&origins);
			for (auto& batch : mesh.batches)
				batch.water = water.contains(batch.material);
			int translucent = 0;
			auto graphics = Upload(state, mesh, translucent, reuse);
			if (!graphics)
			{
				Log::Warning("chunk faces not drawn: {}", graphics.error());
				return nullptr;
			}
			return *graphics;
		}

		/// The key of the cell of this detail a chunk is in
		world::ChunkKey CellOf(const world::ChunkKey& chunk, int detail)
		{
			return {chunk.x >> detail, chunk.y >> detail, chunk.z >> detail};
		}

		/// Whether any of the box is inside every plane
		bool InView(const std::array<engine::FrustumPlane, 6>& frustum, const math::Vector3d& mins, const math::Vector3d& maxs)
		{
			for (const auto& plane : frustum)
			{
				math::Vector3d corner{plane.normal.x >= 0.0f ? maxs.x : mins.x, plane.normal.y >= 0.0f ? maxs.y : mins.y,
					plane.normal.z >= 0.0f ? maxs.z : mins.z};
				if (math::Dot(math::Vector3d(plane.normal), corner) < plane.distance)
					return false;
			}
			return true;
		}

		/// A box in the map's coordinates turned about z as a placement turns it
		std::pair<math::Vector3d, math::Vector3d> Turned(const math::Vector3f& mins, const math::Vector3f& maxs, int turns)
		{
			auto turn = [turns](math::Vector3d v) {
				for (int i = 0; i < ((turns % 4) + 4) % 4; ++i)
					v = {-v.y, v.x, v.z};
				return v;
			};
			auto a = turn(math::Vector3d(mins));
			auto b = turn(math::Vector3d(maxs));
			return {{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}, {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}};
		}

		/// Whether what's drawn next leaves the sun out of its lightmaps, for the shader to draw it
		void SetSunApart(void* c, bool apart)
		{
			auto& state = Current();
			int value = apart ? 1 : 0;
			if (state.sunParameter == value)
				return;
			state.sunParameter = value;
			Virtual<void (*)(void*, int, int)>(c, SetIntParameterSlot)(c, SunApartParameter, value);
		}

		void Bind(void* c, const Graphics& graphics, const Batch& batch)
		{
			SetSunApart(c, graphics.sunApart);
			++Current().stats.binds;
			Virtual<void (*)(void*, void*, void*)>(c, BindSlot)(c, batch.material, nullptr);
			if (batch.page >= 0)
				Virtual<void (*)(void*, void*)>(c, BindLightmapTextureSlot)(c, graphics.pages[static_cast<std::size_t>(batch.page)]);
			else
				Virtual<void (*)(void*, int)>(c, BindLightmapPageSlot)(c, WhiteLightmapPage);
		}

		/// The mesh with the model matrix moved to the placement, relative to the frame
		void DrawPlaced(void* c, const Placement& placement, const math::Vector3d& frame, void* mesh)
		{
			++Current().stats.draws;
			auto offset = placement.origin - frame;
			Virtual<void (*)(void*)>(c, PushMatrixSlot)(c);
			Virtual<void (*)(void*, float, float, float)>(c, TranslateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
				static_cast<float>(offset.z));
			if (placement.turns % 4 != 0)
			{
				double angle = 1.5707963267948966 * placement.turns;
				auto cos = static_cast<float>(std::cos(angle));
				auto sin = static_cast<float>(std::sin(angle));
				// matrix3x4_t, about z, on the local side as Translate's is: about the BSP-insert's own origin
				float rotation[3][4] = {{cos, -sin, 0.0f, 0.0f}, {sin, cos, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}};
				Virtual<void (*)(void*, const float*)>(c, MultMatrixLocalSlot)(c, &rotation[0][0]);
			}
			Virtual<void (*)(void*, int, int)>(mesh, DrawSlot)(mesh, -1, 0);
			Virtual<void (*)(void*)>(c, PopMatrixSlot)(c);
		}

		/// Opaque batches nearest first, then their props, water's surface and translucent batches farthest first
		void DrawPlacements(void* c, std::vector<const Placement*> inView, unsigned long flags, const math::Vector3d& view,
			const math::Vector3d& frame, const std::optional<std::array<engine::FrustumPlane, 6>>& frustum)
		{
			if (inView.empty())
				return;
			auto batchInView = [&](const Placement& placement, const Batch& batch) {
				if (!batch.mesh)
					return false;
				if (!frustum)
					return true;
				auto [mins, maxs] = Turned(batch.mins, batch.maxs, placement.turns);
				auto offset = placement.origin - frame;
				return InView(*frustum, mins + offset, maxs + offset);
			};
			Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, MaterialModel);

			auto distance = [&](const Placement* placement) {
				auto center = (placement->bounds.min + placement->bounds.max) * 0.5 - frame;
				return math::Dot(center - view, center - view);
			};
			// opaque, nearest first so what's behind is mostly hidden already. Each graphics' batches once for all its
			// placements in view, so a material is bound once
			std::sort(inView.begin(), inView.end(), [&](const Placement* a, const Placement* b) { return distance(a) < distance(b); });
			std::vector<const Graphics*> shown;
			for (const auto* placement : inView)
			{
				if (placement->graphics && std::ranges::find(shown, placement->graphics.get()) == shown.end())
					shown.push_back(placement->graphics.get());
			}
			std::vector<const Placement*> drawn;
			for (const auto* graphics : shown)
			{
				for (const auto& batch : graphics->batches)
				{
					if (batch.translucent || batch.water)
						continue;
					drawn.clear();
					for (const auto* placement : inView)
					{
						if (placement->graphics.get() == graphics && batchInView(*placement, batch))
							drawn.push_back(placement);
					}
					if (drawn.empty())
						continue;
					Bind(c, *graphics, batch);
					for (const auto* placement : drawn)
						DrawPlaced(c, *placement, frame, batch.mesh);
				}
			}

			// their props, before anything see-through
			std::vector<PropPlacement> props;
			for (const auto* placement : inView)
			{
				if (placement->source && placement->source->props)
					props.push_back({placement->source->props, placement->origin, placement->turns});
				else if (placement->props)
					props.push_back({placement->props, placement->origin, placement->turns});
			}
			SetSunApart(c, false);
			DrawStaticProps(props, (flags & ReflectionPass) != 0);

			// water's surface, not into its own reflection or refraction
			if ((flags & WaterSurfacePass) && !(flags & (ReflectionPass | RefractionPass)))
			{
				for (const auto* placement : inView)
				{
					if (!placement->graphics)
						continue;
					for (const auto& batch : placement->graphics->batches)
					{
						if (!batch.water || batch.translucent || !batchInView(*placement, batch))
							continue;
						Bind(c, *placement->graphics, batch);
						DrawPlaced(c, *placement, frame, batch.mesh);
					}
				}
			}

			// translucent: the farthest placement first
			std::sort(inView.begin(), inView.end(), [&](const Placement* a, const Placement* b) { return distance(a) > distance(b); });
			for (const auto* placement : inView)
			{
				if (!placement->graphics)
					continue;
				for (const auto& batch : placement->graphics->batches)
				{
					if (!batch.translucent || !batchInView(*placement, batch))
						continue;
					Bind(c, *placement->graphics, batch);
					DrawPlaced(c, *placement, frame, batch.mesh);
				}
			}
		}

		void DrawBspInserts(unsigned long flags, const math::Vector3d& view);
		void DrawGhost(void* c, const math::Vector3d& frame);

		/// Whether placements far away cast into a square: only the coarse levels'. Their ground overlaps the loaded chunks'
		/// and stands a little above it, which the finer levels' smaller biases would see as shadow
		bool FarCasts(const SunSquare& square)
		{
			return square.half >= SunTileSize(2) * 0.5;
		}

		/// What the placements casting into a square and their props are, in no order
		std::uint64_t SunCasterSignature(const State& state, const SunBasis& basis, const SunSquare& square)
		{
			std::uint64_t signature = 0;
			for (const auto& placement : state.placements)
			{
				if ((placement.farAway && !FarCasts(square)) || !SquareTouches(basis, square, placement.bounds.min, placement.bounds.max))
					continue;
				const auto* props = placement.source && placement.source->props ? placement.source->props.get() : placement.props.get();
				std::uint64_t hash = 1469598103934665603ull;
				for (std::uint64_t part : {static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(placement.graphics.get())),
						 static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(props)),
						 std::bit_cast<std::uint64_t>(placement.origin.x), std::bit_cast<std::uint64_t>(placement.origin.y),
						 std::bit_cast<std::uint64_t>(placement.origin.z), static_cast<std::uint64_t>(placement.turns)})
					hash = (hash ^ part) * 1099511628211ull;
				signature += hash;
			}
			return signature;
		}

		/// The opaque batches casting into a square, with the bound material, and their props
		void DrawSunCasters(const State& state, void* c, const SunBasis& basis, const SunSquare& square, const std::array<float, 16>& clip,
			const std::array<int, 4>& viewport, const math::Vector3d& frame)
		{
			Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, MaterialModel);
			std::vector<PropPlacement> props;
			for (const auto& placement : state.placements)
			{
				if ((placement.farAway && !FarCasts(square)) || !SquareTouches(basis, square, placement.bounds.min, placement.bounds.max))
					continue;
				if (placement.source && placement.source->props)
					props.push_back({placement.source->props, placement.origin, placement.turns});
				else if (placement.props)
					props.push_back({placement.props, placement.origin, placement.turns});
				if (!placement.graphics)
					continue;
				for (const auto& batch : placement.graphics->batches)
				{
					if (!batch.mesh || batch.translucent || batch.water)
						continue;
					auto [mins, maxs] = Turned(batch.mins, batch.maxs, placement.turns);
					if (SquareTouches(basis, square, mins + placement.origin, maxs + placement.origin))
						DrawPlaced(c, placement, frame, batch.mesh);
				}
			}
			DrawStaticPropDepth(props, clip, viewport);
		}

		/// The sun's tiles due this frame, and its constants for the frame
		void UpdateSun(State& state, void* c, const math::Vector3d& view, const math::Vector3d& frame)
		{
			auto start = std::chrono::steady_clock::now();
			auto draws = state.sun.draws;
			auto sky = WorldSky();
			state.sun.Update(c, sky ? std::optional(sky->direction) : std::nullopt, sky ? sky->sun : math::Vector3d{}, view + frame, frame,
				[&state](const SunBasis& basis, const SunSquare& square) { return SunCasterSignature(state, basis, square); },
				[&state, frame](void* context, const SunBasis& basis, const SunSquare& square, const std::array<float, 16>& clip,
					const std::array<int, 4>& viewport) { DrawSunCasters(state, context, basis, square, clip, viewport, frame); });
			state.stats.sunDraws += state.sun.draws - draws;
			state.stats.sunMs += MillisecondsSince(start);
		}

		void Draw(unsigned long flags, const math::Vector3d& view)
		{
			auto& state = Current();
			if (state.hidden)
				return;
			auto start = std::chrono::steady_clock::now();
			DrawBspInserts(flags, view);
			++state.stats.passes;
			state.stats.drawMs += MillisecondsSince(start);
		}

		void DrawBspInserts(unsigned long flags, const math::Vector3d& view)
		{
			auto& state = Current();
			if ((flags & ShadowDepthPass) || (state.placements.empty() && !state.ghost) || !state.materials || !world::CurrentWorld())
				return;
			RenderContext context(state.materials);
			if (!context)
				return;
			auto* c = *context;
			auto frame = engine::ClientFrame().value_or(math::Vector3d{});
			state.sunParameter = -1;
			// the main view's lists, which have the skybox flag when it draws the sky
			if (state.sunDue && state.sunApart && !(flags & (ShadowDepthPass | RefractionPass | ReflectionPass)))
			{
				state.sunDue = false;
				UpdateSun(state, c, view, frame);
			}
			auto frustum = engine::ViewFrustum();
			std::vector<const Placement*> inView;
			for (const auto& placement : state.placements)
			{
				if (!frustum || InView(*frustum, placement.bounds.min - frame, placement.bounds.max - frame))
					inView.push_back(&placement);
			}
			if (inView.empty())
			{
				SetSunApart(c, false);
				DrawGhost(c, frame);
				return;
			}
			state.stats.placements += static_cast<long long>(inView.size());
			std::vector<const Placement*> farAway;
			std::vector<const Placement*> closer;
			for (const auto* placement : inView)
				(placement->farAway ? farAway : closer).push_back(placement);
			if (!farAway.empty())
			{
				// in a depth range of their own, behind what's near
				auto projection = CurrentProjection();
				double nearPlane = std::max(FarPassNearest, (state.world->range - state.world->chunkSize) * 0.5);
				auto squeeze = projection ? FarPassDepth(*projection, nearPlane) : std::nullopt;
				if (squeeze)
				{
					Virtual<void (*)(void*, bool, bool, bool)>(c, ClearBuffersSlot)(c, false, true, false);
					Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, MaterialProjection);
					Virtual<void (*)(void*)>(c, PushMatrixSlot)(c);
					Virtual<void (*)(void*, const float*)>(c, MultMatrixSlot)(c, squeeze->data());
				}
				DrawPlacements(c, farAway, flags, view, frame, frustum);
				if (squeeze)
				{
					Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, MaterialProjection);
					Virtual<void (*)(void*)>(c, PopMatrixSlot)(c);
					Virtual<void (*)(void*, bool, bool, bool)>(c, ClearBuffersSlot)(c, false, true, false);
				}
			}
			DrawPlacements(c, closer, flags, view, frame, frustum);
			SetSunApart(c, false);
			DrawGhost(c, frame);
		}

		/// The preview, after everything else: its far mesh see-through, tinted
		void DrawGhost(void* c, const math::Vector3d& frame)
		{
			auto& state = Current();
			if (!state.ghost)
				return;
			if (!state.ghostMaterial)
			{
				state.ghostMaterial = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(state.materials, FindMaterialSlot)(
					state.materials, GhostMaterial, "Other textures", true, nullptr);
				if (!state.ghostMaterial)
					return;
				Virtual<void (*)(void*)>(state.ghostMaterial, MaterialAddRefSlot)(state.ghostMaterial);
			}
			Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, MaterialModel);
			Virtual<void (*)(void*, float)>(state.ghostMaterial, AlphaModulateSlot)(state.ghostMaterial, GhostAlpha);
			Virtual<void (*)(void*, float, float, float)>(state.ghostMaterial, ColorModulateSlot)(state.ghostMaterial, 0.6f, 0.9f, 1.0f);
			Virtual<void (*)(void*, void*, void*)>(c, BindSlot)(c, state.ghostMaterial, nullptr);
			Virtual<void (*)(void*, int)>(c, BindLightmapPageSlot)(c, WhiteLightmapPage);
			for (const auto& batch : state.ghost->graphics->batches)
			{
				if (batch.mesh)
					DrawPlaced(c, *state.ghost, frame, batch.mesh);
			}
		}
	}

	std::expected<void, std::string> InstallBspInsertRenderer()
	{
		auto& state = Current();
		state.stats.on = platform::HasLaunchOption(StatsOption);
		state.hidden = platform::HasLaunchOption(HiddenOption);
		if (state.hidden)
			Log::Info("{}: inserts aren't drawn", HiddenOption);
		// the stock shaders don't draw the sun over the lightmaps
		bool stockShaders = platform::HasLaunchOption(StockShadersOption);
		state.worldShader = !stockShaders;
		state.sunApart = !platform::HasLaunchOption(BakedSunOption) && !stockShaders;
		state.sun.debug = platform::HasLaunchOption(SunDebugOption);
		if (!state.sunApart)
			Log::Info("{}: the sun stays in the lightmaps, without shadow maps", stockShaders ? StockShadersOption : BakedSunOption);
		engine::OnWorldListsDrawn(&Draw);
		return {};
	}

	namespace
	{
		void ReleaseChunks(State& state)
		{
			for (auto& [key, cell] : state.farCells)
			{
				if (cell.graphics)
					Release(state, *cell.graphics);
			}
			state.farCells.clear();
			state.farWanted.clear();
			state.farDrawn.clear();
			state.snapshot = nullptr;
			state.farCentre.reset();
		}

		/// A far cell's props, lit as a chunk is before it's relit: by the open sky and the sun
		std::shared_ptr<const StaticProps> FarProps(const State& state, const FarCell& cell)
		{
			bool hdr = HdrType(state) != 0;
			auto sky = SkyOf(state, *state.world, hdr);
			world::ChunkContent content;
			content.props = cell.props;
			auto compiled = world::CompileChunk(content, cell.bounds.min, sky ? &*sky : nullptr);
			if (!compiled)
				return nullptr;
			gmxbsp::Map map;
			if (!gmxbsp::LoadMemory(compiled->bsp.data(), compiled->bsp.size(), map))
				return nullptr;
			auto lighting = world::ModelLighting::FromMap(map, hdr);
			std::optional<world::Sun> sun;
			if (sky)
				sun = SunOf(*sky);
			return StaticPropsOf(map, compiled->props, lighting, sun);
		}

		/// A made far cell's graphics, with the loaded chunks in cutBy cut out of it
		void BuildFarCell(State& state, const world::FarKey& key, FarCell& cell, std::vector<world::ChunkKey> cutBy, const math::Vector3d& viewer)
		{
			const auto& world = *state.world;
			// moved, not cut differently: its faces are the same, so its lightmap page is kept
			auto old = std::move(cell.graphics);
			bool sameFaces = old && cell.built && cutBy == cell.cutBy;
			cell.cutBy = std::move(cutBy);
			std::vector<world::BrushFace> faces;
			for (const auto& face : world::FacesOf(cell.brushes))
			{
				std::vector<world::BrushFace> pieces{face};
				for (const auto& chunkKey : cell.cutBy)
				{
					auto column = world::ChunkBounds(chunkKey, world.chunkSize);
					std::vector<world::BrushFace> left;
					for (const auto& piece : pieces)
					{
						double low = piece.points.front().z;
						double high = low;
						for (const auto& point : piece.points)
						{
							low = std::min(low, point.z);
							high = std::max(high, point.z);
						}
						if (high < column.min.z || low > column.max.z)
							left.push_back(piece);
						else
							std::ranges::move(world::OutsideColumn(piece, column), std::back_inserter(left));
					}
					pieces = std::move(left);
				}
				std::ranges::move(pieces, std::back_inserter(faces));
			}
			// triangles in a loaded chunk's column, whatever their height: a chunk's triangles can reach past it
			world::TriangleMesh kept;
			kept.vertices = cell.mesh.vertices;
			kept.materials = cell.mesh.materials;
			auto morph = world::FarMorphOf(world.chunkSize, key.detail);
			cell.morphs = false;
			for (auto& vertex : kept.vertices)
			{
				if (vertex.morph == 0.0)
					continue;
				cell.morphs = true;
				vertex.position.z += vertex.morph * morph.At(math::Length(vertex.position - viewer));
			}
			cell.morphedFrom = viewer;
			for (const auto& triangle : cell.mesh.triangles)
			{
				math::Vector3d middle{};
				for (auto corner : triangle.vertices)
					middle += cell.mesh.vertices[corner].position / 3.0;
				bool cut = std::ranges::any_of(cell.cutBy, [&](const world::ChunkKey& chunkKey) {
					auto column = world::ChunkBounds(chunkKey, world.chunkSize);
					return middle.x >= column.min.x && middle.x < column.max.x && middle.y >= column.min.y && middle.y < column.max.y;
				});
				if (!cut)
					kept.triangles.push_back(triangle);
			}
			std::set<std::string, std::less<>> water;
			for (const auto& brush : cell.brushes)
			{
				for (const auto& side : brush.sides)
				{
					if ((brush.contents & world::ContentsWater) && side.normal.z > 0.5)
						water.insert(side.material);
				}
			}
			cell.graphics = UploadFaces(state, faces, world::WithSkirts(kept, SkirtDepth(world, key.detail), world.chunkSize), cell.bounds.min, water,
				sameFaces ? old.get() : nullptr);
			if (old)
				Release(state, *old);
			if (!cell.staticProps && !cell.props.empty())
				cell.staticProps = FarProps(state, cell);
			cell.built = true;
			cell.stale = false;
		}

		/// The loaded chunks that cut each far cell: those with their graphics made, so none leaves a hole while it loads
		std::map<world::FarKey, std::vector<world::ChunkKey>> FarCuts(const State& state, const world::ChunkSnapshot& snapshot, int coarsest)
		{
			std::map<world::FarKey, std::vector<world::ChunkKey>> cuts;
			for (const auto& [chunkKey, chunk] : snapshot.chunks)
			{
				const auto* piece = chunk->generated ? dynamic_cast<const engine::BspInsertPiece*>(chunk->generated.get()) : nullptr;
				if (!piece || !state.maps.contains(piece->Collision().Map()))
					continue;
				for (int detail = world::FarFinest; detail <= coarsest; ++detail)
					cuts[{detail, CellOf(chunkKey, detail)}].push_back(chunkKey);
			}
			return cuts;
		}

		/// Far cells picked around the viewer on a worker thread
		void PickFar(State& state, const math::Vector3d& viewer)
		{
			if (!state.farMaker)
			{
				auto threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency() / 4));
				auto sky = SkyOf(state, *state.world, HdrType(state) != 0);
				state.farMaker = std::make_unique<world::FarCellMaker>(state.world, threads,
					[] { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); },
					sky ? std::optional(sky->direction) : std::nullopt);
			}
			state.farMaker->Pick(viewer, state.world->farRange);
		}

		/// Takes in the latest pick, and has the cells in it that aren't made made
		void WantFar(State& state)
		{
			if (!state.farMaker)
				return;
			auto picked = state.farMaker->TakePicked();
			if (!picked)
				return;
			state.farWanted = std::move(picked->first);
			state.stats.wantMs += picked->second;
			++state.stats.wants;
			std::vector<world::FarKey> missing;
			for (const auto& key : state.farWanted)
			{
				if (!state.farCells.contains(key))
					missing.push_back(key);
			}
			state.farMaker->Want(std::move(missing));
		}

		/// Takes in made far cells, builds their graphics within a budget, and picks what's drawn
		/// Whether the viewer has moved far enough since a cell's mesh was morphed for any of it to move again
		bool Remorph(const world::World& world, const world::FarKey& key, const FarCell& cell, const math::Vector3d& viewer)
		{
			if (!cell.morphs)
				return false;
			auto morph = world::FarMorphOf(world.chunkSize, key.detail);
			if (math::Length(viewer - cell.morphedFrom) < morph.step)
				return false;
			const auto& box = cell.bounds;
			math::Vector3d farthest{std::max(std::abs(viewer.x - box.min.x), std::abs(viewer.x - box.max.x)),
				std::max(std::abs(viewer.y - box.min.y), std::abs(viewer.y - box.max.y)),
				std::max(std::abs(viewer.z - box.min.z), std::abs(viewer.z - box.max.z))};
			// all of it on one side of the band, now and when last morphed
			auto outside = [&](const math::Vector3d& from) {
				return world::DistanceTo(box, from) > morph.end + morph.step || math::Length(farthest) < morph.start - morph.step;
			};
			return !(outside(viewer) && outside(cell.morphedFrom));
		}

		void UpdateFar(State& state, const world::ChunkSnapshot& snapshot, bool chunksChanged, const math::Vector3d& viewer)
		{
			std::set<world::FarKey> wanted(state.farWanted.begin(), state.farWanted.end());
			if (state.farMaker)
			{
				for (auto& [key, chunk] : state.farMaker->Take())
				{
					if (!wanted.contains(key) || state.farCells.contains(key))
						continue;
					auto& cell = state.farCells[key];
					for (auto& layer : chunk.layers)
					{
						std::ranges::move(layer.brushes, std::back_inserter(cell.brushes));
						world::Append(cell.mesh, layer.mesh);
						std::ranges::move(layer.bspInserts, std::back_inserter(cell.bspInserts));
						std::ranges::move(layer.props, std::back_inserter(cell.props));
					}
					cell.bounds = chunk.request.bounds;
				}
			}
			if (chunksChanged)
			{
				for (auto& [key, cell] : state.farCells)
					cell.stale = true;
			}

			int coarsest = state.farWanted.empty() ? world::FarFinest : state.farWanted.front().detail;
			std::optional<std::map<world::FarKey, std::vector<world::ChunkKey>>> cuts;
			auto start = std::chrono::steady_clock::now();
			// coarsest and nearest first, as they're wanted
			for (const auto& key : state.farWanted)
			{
				auto found = state.farCells.find(key);
				if (found == state.farCells.end() ||
					(found->second.built && !found->second.stale && !Remorph(*state.world, key, found->second, viewer)))
					continue;
				if (MillisecondsSince(start) > FarBuildMilliseconds)
					break;
				if (!cuts)
					cuts = FarCuts(state, snapshot, coarsest);
				std::vector<world::ChunkKey> cutBy;
				if (auto cut = cuts->find(key); cut != cuts->end())
					cutBy = cut->second;
				auto& cell = found->second;
				if (cell.built && cutBy == cell.cutBy && !Remorph(*state.world, key, cell, viewer))
				{
					cell.stale = false;
					continue;
				}
				BuildFarCell(state, key, cell, std::move(cutBy), viewer);
			}

			std::vector<world::FarKey> made;
			for (const auto& [key, cell] : state.farCells)
			{
				if (cell.built)
					made.push_back(key);
			}
			state.farDrawn = world::FarCellsToDraw(state.farWanted, made);
			std::set<world::FarKey> drawn(state.farDrawn.begin(), state.farDrawn.end());
			for (auto it = state.farCells.begin(); it != state.farCells.end();)
			{
				if (wanted.contains(it->first) || drawn.contains(it->first))
				{
					++it;
					continue;
				}
				if (it->second.graphics)
					Release(state, *it->second.graphics);
				it = state.farCells.erase(it);
			}
		}

		void UpdateBspInserts(State& state, const math::Vector3d& viewer)
		{
			Relights().SetViewer(viewer);
			if (!state.materials)
			{
				state.materials = Interface("materialsystem.dll", MaterialSystemVersion);
				state.hardware = Interface("shaderapidx9.dll", HardwareConfigVersion);
				if (!state.materials)
					return;
			}

			auto world = world::CurrentWorld();
			if (world != state.world)
				state.skyOverride.reset();
			// a new sky lights everything again: BSP-inserts from their own bake, the ground as it's made
			if (world != state.world || state.skyChanges != state.skyChangesSeen)
			{
				state.placements.clear();
				state.water.clear();
				state.closeBy = {};
				for (auto& [map, graphics] : state.maps)
					Release(state, graphics);
				state.maps.clear();
				ForgetStaticPropFiles();
				++state.lightingVersion;
				state.failed.clear();
				ReleaseChunks(state);
				state.farMaker.reset();
				state.chunkCache = world ? std::make_shared<world::ChunkCache>(world, ChunksKept) : nullptr;
				state.relightAreas = world ? std::make_shared<RelightAreas>() : nullptr;
				state.loader.reset();
				state.prepared.clear();
				state.world = world;
				state.skyChangesSeen = state.skyChanges;
				state.sun.Forget();
			}
			if (state.sunApart && state.world)
				state.sun.Prepare(state.materials);
			state.sunDue = true;
			// models' shadows fall with the sun
			auto sky = state.world ? WorldSky() : std::nullopt;
			math::Vector3d shadows = sky ? sky->direction : math::Vector3d{0.0, 0.0, -1.0};
			if (shadows != state.shadowDirection && SetShadowDirection(shadows))
				state.shadowDirection = shadows;

			for (auto& [map, graphics] : state.maps)
				TakeRelit(state, graphics);
			FinishInserts(state);

			// BSP-inserts up close: the loaded chunks'
			auto chunks = engine::LoadedChunks();
			if (chunks != state.closeBy.of)
			{
				state.closeBy = {};
				state.closeBy.of = chunks;
			}
			if (chunks && state.closeBy.placements.empty() && state.closeBy.maps.empty())
			{
				auto& closeBy = state.closeBy;
				std::map<const world::CollisionPiece*, world::ChunkKey> generated;
				for (const auto& [key, chunk] : chunks->chunks)
				{
					if (chunk->generated)
						generated.emplace(chunk->generated.get(), key);
				}
				for (const auto& piece : chunks->pieces)
				{
					const auto* bspInsert = dynamic_cast<const engine::BspInsertPiece*>(piece.get());
					if (!bspInsert)
						continue;
					const auto& map = bspInsert->Collision().Map();
					std::optional<world::ChunkKey> chunk;
					if (auto found = generated.find(piece.get()); found != generated.end())
						chunk = found->second;
					const auto* graphics = BspInsertOf(state, map, [&] {
						return std::expected<std::filesystem::path, std::string>(bspInsert->Collision().File());
					}, chunk);
					if (!graphics)
						continue;
					closeBy.maps.insert(map);
					const auto& origin = bspInsert->Origin();
					closeBy.placed.insert({map, {origin.x, origin.y, origin.z}});
					// solid chunks under the ground have nothing to draw
					if (graphics->full && !graphics->full->batches.empty())
						closeBy.placements.push_back({graphics->full, origin, bspInsert->QuarterTurns(), bspInsert->Bounds(), graphics});
				}
			}
			auto placements = state.closeBy.placements;
			auto used = state.closeBy.maps;
			const auto& close = state.closeBy.placed;
			if (state.world && chunks)
			{
				// the cells morph from where they were picked, so they're picked again each morph step of the finest
				auto farCentre = world::ChunkAt(viewer, world::FarMorphOf(state.world->chunkSize, world::FarFinest).step);
				if (farCentre != state.farCentre)
				{
					PickFar(state, viewer);
					state.farCentre = farCentre;
				}
				WantFar(state);
				UpdateFar(state, *chunks, chunks != state.snapshot || state.insertsChanged, viewer);
				state.insertsChanged = false;
				state.snapshot = chunks;
				for (const auto& key : state.farDrawn)
				{
					const auto& cell = state.farCells.at(key);
					if (cell.graphics || cell.staticProps)
						placements.push_back({cell.graphics, cell.bounds.min, 0, cell.bounds, nullptr, true, cell.staticProps});
				}

				// BSP-inserts placed while the map runs, past the loaded chunks
				for (const auto& bspInsert : engine::PlacedBspInserts())
				{
					if (close.contains({bspInsert.map, {bspInsert.origin.x, bspInsert.origin.y, bspInsert.origin.z}}) ||
						world::DistanceTo(bspInsert.bounds, viewer) > state.world->farRange)
						continue;
					const auto* graphics = BspInsertOf(state, bspInsert.map, [&] { return engine::BspInsertMapPath(bspInsert.map); });
					if (!graphics)
						continue;
					used.insert(bspInsert.map);
					placements.push_back({graphics->distant, bspInsert.origin, bspInsert.quarterTurns, bspInsert.bounds, nullptr, true});
				}

				// BSP-inserts past the loaded chunks, once each however many far cells they overlap
				std::set<std::string, std::less<>> distant;
				for (const auto& key : state.farDrawn)
				{
					for (const auto& bspInsert : state.farCells.at(key).bspInserts)
					{
						if (!distant.insert(bspInsert.id).second ||
							close.contains({bspInsert.map, {bspInsert.origin.x, bspInsert.origin.y, bspInsert.origin.z}}))
							continue;
						const auto* graphics = BspInsertOf(state, bspInsert.map, [&] { return engine::BspInsertMapPath(bspInsert.map); });
						if (!graphics)
							continue;
						used.insert(bspInsert.map);
						placements.push_back({graphics->distant, bspInsert.origin, bspInsert.quarterTurns, bspInsert.bounds, nullptr, true});
					}
				}
			}
			state.ghost.reset();
			if (state.preview && state.world)
			{
				const auto& preview = *state.preview;
				auto local = engine::BspInsertMapBounds(preview.map);
				const auto* graphics = local ? BspInsertOf(state, preview.map, [&] { return engine::BspInsertMapPath(preview.map); }) : nullptr;
				if (graphics && graphics->distant)
				{
					used.insert(preview.map);
					state.ghost = Placement{graphics->distant, preview.origin, preview.quarterTurns,
						world::PlacedBounds(*local, preview.origin, preview.quarterTurns)};
				}
			}
			state.placements = std::move(placements);
			state.water.clear();
			for (const auto& placement : state.placements)
			{
				if (!placement.source)
					continue;
				for (const auto& water : placement.source->water)
				{
					auto [mins, maxs] = Turned(water.bounds.min.ToFloat(), water.bounds.max.ToFloat(), placement.turns);
					state.water.push_back({{mins + placement.origin, maxs + placement.origin}, water.surfaceZ + placement.origin.z, water.material});
				}
			}
			for (auto it = state.maps.begin(); it != state.maps.end();)
			{
				if (used.contains(it->first))
				{
					++it;
					continue;
				}
				Release(state, it->second);
				it = state.maps.erase(it);
				++state.lightingVersion;
			}
		}

		void LogStats(const State& state, Stats& stats)
		{
			++stats.frames;
			auto elapsed = MillisecondsSince(stats.since);
			if (elapsed < StatsSeconds * 1000.0)
				return;
			double frames = stats.frames;
			Log::Info("insert stats: {:.2f} ms a frame ({:.0f} FPS), worst {:.1f} ms, {:.1f} passes, {:.0f} draws, {:.0f} binds, {:.1f} cities "
				"in view a pass, draw {:.2f} ms, update {:.2f} ms, worst {:.1f} ms; far cells {} wanted, {} made, {} drawn, picked {} times "
				"taking {:.1f} ms; sun tiles {:.2f} drawn, {:.2f} ms", elapsed / frames, frames * 1000.0 / elapsed, stats.worstFrameMs, stats.passes / frames,
				static_cast<double>(stats.draws) / frames, static_cast<double>(stats.binds) / frames,
				stats.passes > 0 ? static_cast<double>(stats.placements) / stats.passes : 0.0, stats.drawMs / frames, stats.updateMs / frames,
				stats.worstUpdateMs, state.farWanted.size(), state.farCells.size(), state.farDrawn.size(), stats.wants,
				stats.wants > 0 ? stats.wantMs / stats.wants : 0.0, static_cast<double>(stats.sunDraws) / frames, stats.sunMs / frames);
			stats = Stats{.on = true, .lastFrame = stats.lastFrame};
		}
	}

	std::optional<SeenWater> WaterSeenFrom(const math::Vector3d& eye)
	{
		const auto& state = Current();
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		auto at = eye + frame;
		std::optional<SeenWater> best;
		for (std::size_t i = 0; i < state.water.size(); ++i)
		{
			const auto& water = state.water[i];
			const auto& b = water.bounds;
			bool inside = at.x >= b.min.x && at.x <= b.max.x && at.y >= b.min.y && at.y <= b.max.y && at.z >= b.min.z && at.z <= water.surfaceZ;
			double dx = std::max({b.min.x - at.x, 0.0, at.x - b.max.x});
			double dy = std::max({b.min.y - at.y, 0.0, at.y - b.max.y});
			double dz = at.z - water.surfaceZ;
			double distance = inside ? 0.0 : std::sqrt(dx * dx + dy * dy + dz * dz);
			if (best && (best->eyeIn > inside || (best->eyeIn == inside && best->distance <= distance)))
				continue;
			best = SeenWater{static_cast<int>(i), inside, distance, water.surfaceZ - frame.z, water.material};
		}
		return best;
	}

	std::optional<SeenWater> WaterById(int id)
	{
		const auto& state = Current();
		if (id < 0 || static_cast<std::size_t>(id) >= state.water.size())
			return std::nullopt;
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		const auto& water = state.water[static_cast<std::size_t>(id)];
		return SeenWater{id, false, 0.0, water.surfaceZ - frame.z, water.material};
	}

	bool BoxInWater(int id, const math::Vector3d& mins, const math::Vector3d& maxs)
	{
		const auto& state = Current();
		if (id < 0 || static_cast<std::size_t>(id) >= state.water.size())
			return false;
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		const auto& water = state.water[static_cast<std::size_t>(id)];
		auto lo = mins + frame, hi = maxs + frame;
		const auto& b = water.bounds;
		return lo.x <= b.max.x && hi.x >= b.min.x && lo.y <= b.max.y && hi.y >= b.min.y && lo.z <= water.surfaceZ && hi.z >= b.min.z;
	}

	void SetBspInsertPreview(std::optional<BspInsertPreview> preview)
	{
		Current().preview = std::move(preview);
	}

	std::optional<world::SkyLight> WorldSky()
	{
		const auto& state = Current();
		auto world = world::CurrentWorld();
		if (!world)
			return std::nullopt;
		return SkyOf(state, *world, HdrType(state) != 0);
	}

	int CurrentHdrType()
	{
		return HdrType(Current());
	}

	void SetSkyOverride(std::optional<world::SkyKeys> keys)
	{
		auto& state = Current();
		if (state.skyOverride == keys)
			return;
		state.skyOverride = std::move(keys);
		++state.skyChanges;
	}

	std::optional<world::SkyKeys> CurrentSkyKeys()
	{
		const auto& state = Current();
		if (state.skyOverride)
			return state.skyOverride;
		auto world = world::CurrentWorld();
		return world ? world->skyKeys : std::nullopt;
	}

	bool SkyOverridden()
	{
		return Current().skyOverride.has_value();
	}

	std::shared_ptr<const world::ModelLighting> BspInsertModelLighting(std::string_view map)
	{
		const auto& maps = Current().maps;
		auto known = maps.find(map);
		return known != maps.end() ? known->second.lighting : nullptr;
	}

	std::uint64_t BspInsertLightingVersion()
	{
		return Current().lightingVersion;
	}

	void UpdateBspInsertRenderer(const math::Vector3d& viewer)
	{
		auto& state = Current();
		auto start = std::chrono::steady_clock::now();
		UpdateBspInserts(state, viewer);
		if (!state.stats.on)
			return;
		double update = MillisecondsSince(start);
		auto& stats = state.stats;
		stats.updateMs += update;
		stats.worstUpdateMs = std::max(stats.worstUpdateMs, update);
		auto now = std::chrono::steady_clock::now();
		if (stats.lastFrame)
			stats.worstFrameMs = std::max(stats.worstFrameMs, std::chrono::duration<double, std::milli>(now - *stats.lastFrame).count());
		stats.lastFrame = now;
		LogStats(state, stats);
	}
}
