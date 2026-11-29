#include "gmx/client/ground_renderer.h"

#include "gmx/log.h"
#include "gmx/lua/lua_calls_patch.h"
#include "gmx/lua/userdata.h"
#include "gmx/world/world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <vector>

namespace gmx::client
{
	namespace
	{
		constexpr const char* RegistryKey = "gmx.ground";

		// Runs once in the client state. Globals are looked up when called: the libraries may not exist yet
		constexpr const char* Chunk = R"lua(
local ground = {}
local material, lightmap

function ground.setup(name, r, g, b, hdr)
	material = Material(name)
	local target = hdr and "_gmx_ground_light_hdr" or "_gmx_ground_light"
	local format = hdr and IMAGE_FORMAT_RGBA16161616 or IMAGE_FORMAT_RGBA8888
	lightmap = GetRenderTargetEx(target, 4, 4, RT_SIZE_LITERAL, MATERIAL_RT_DEPTH_NONE, bit.bor(1, 256, 512), 0, format)
	render.PushRenderTarget(lightmap)
	render.Clear(r, g, b, 255)
	render.PopRenderTarget()
	return material:Width(), material:Height(), material:GetFloat("$detailscale") or 0
end

function ground.start(count)
	render.SetMaterial(material)
	render.SetLightmapTexture(lightmap)
	mesh.Begin(MATERIAL_QUADS, count)
end

local up, alongU, alongV = Vector(0, 0, 1), Vector(1, 0, 0), Vector(0, -1, 0)

local function corner(x, y, z, u, v)
	mesh.Position(Vector(x, y, z))
	mesh.Normal(up)
	mesh.TangentS(alongU)
	mesh.TangentT(alongV)
	mesh.TexCoord(0, u, v)
	mesh.TexCoord(1, 0.5, 0.5)
	mesh.TexCoord(2, 0, 0)
	mesh.Color(255, 255, 255, 255)
	mesh.AdvanceVertex()
end

function ground.quad(z, x0, y0, u0, v0, x1, y1, u1, v1, x2, y2, u2, v2, x3, y3, u3, v3)
	corner(x0, y0, z, u0, v0)
	corner(x1, y1, z, u1, v1)
	corner(x2, y2, z, u2, v2)
	corner(x3, y3, z, u3, v3)
end

function ground.finish()
	mesh.End()
end

return ground
)lua";

		constexpr double Tile = 8192.0;
		constexpr int TilesOut = 4;
		/// The ground stops here, past any view distance the engine draws to
		constexpr double Reach = 1048576.0;

		struct Rect
		{
			double x0, y0, x1, y1;
		};

		struct State
		{
			std::shared_ptr<const world::World> prepared;
			bool hdr = false;
			double width = 512.0;
			double height = 512.0;
			/// Texture coordinates come off in steps of this, so the base and detail textures both stay continuous
			double period = 1.0;
			bool failed = false;
			const world::World* holesWorld = nullptr;
			double holesX = 0.0;
			double holesY = 0.0;
			std::vector<Rect> holes;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// Pushes ground[function], or nothing when the ground's Lua isn't there
		bool PushFunction(const lua::Api& api, lua::lua_State* L, const char* function)
		{
			api.getfield(L, lua::RegistryIndex, RegistryKey);
			if (api.type(L, -1) != lua::Table)
			{
				api.settop(L, -2);
				return false;
			}
			api.getfield(L, -1, function);
			api.remove(L, -2);
			return true;
		}

		bool Call(const lua::Api& api, lua::lua_State* L, int arguments, int results, const char* what)
		{
			if (lua::PCallInFrame(L, arguments, results) == 0)
				return true;
			auto& state = Current();
			if (!state.failed)
				Log::Warning("ground: {} failed: {}", what, api.tolstring(L, -1, nullptr) ? api.tolstring(L, -1, nullptr) : "?");
			state.failed = true;
			api.settop(L, -2);
			return false;
		}

		std::optional<math::Vector3d> Camera(const lua::Api& api, lua::lua_State* L)
		{
			int top = api.gettop(L);
			api.getfield(L, lua::GlobalsIndex, "EyePos");
			if (lua::PCallInFrame(L, 0, 1) != 0)
			{
				api.settop(L, top);
				return std::nullopt;
			}
			auto vector = lua::VectorRef::At(api, L, -1);
			auto camera = vector ? std::optional(vector->Get()) : std::nullopt;
			api.settop(L, top);
			return camera;
		}

		bool HdrEnabled(const lua::Api& api, lua::lua_State* L)
		{
			int top = api.gettop(L);
			api.getfield(L, lua::GlobalsIndex, "render");
			if (api.type(L, -1) != lua::Table)
			{
				api.settop(L, top);
				return false;
			}
			api.getfield(L, -1, "GetHDREnabled");
			bool hdr = lua::PCallInFrame(L, 0, 1) == 0 && api.toboolean(L, -1);
			api.settop(L, top);
			return hdr;
		}

		/// a minus the hole, as up to four rects
		void Subtract(const Rect& a, const Rect& hole, std::vector<Rect>& out)
		{
			if (hole.x1 <= hole.x0 || hole.y1 <= hole.y0 || hole.x0 >= a.x1 || hole.x1 <= a.x0 || hole.y0 >= a.y1 || hole.y1 <= a.y0)
				return out.push_back(a);
			if (hole.x0 > a.x0)
				out.push_back({a.x0, a.y0, hole.x0, a.y1});
			if (hole.x1 < a.x1)
				out.push_back({hole.x1, a.y0, a.x1, a.y1});
			double mx0 = std::max(a.x0, hole.x0);
			double mx1 = std::min(a.x1, hole.x1);
			if (hole.y0 > a.y0)
				out.push_back({mx0, a.y0, mx1, hole.y0});
			if (hole.y1 < a.y1)
				out.push_back({mx0, hole.y1, mx1, a.y1});
		}

		std::vector<Rect> Pieces(const math::Vector3d& camera, const std::vector<Rect>& holes)
		{
			double cx = std::floor(camera.x / Tile) * Tile;
			double cy = std::floor(camera.y / Tile) * Tile;
			std::vector<Rect> tiles;
			for (int i = -TilesOut; i <= TilesOut; ++i)
			{
				for (int j = -TilesOut; j <= TilesOut; ++j)
					tiles.push_back({cx + i * Tile, cy + j * Tile, cx + (i + 1) * Tile, cy + (j + 1) * Tile});
			}
			Rect grid{cx - TilesOut * Tile, cy - TilesOut * Tile, cx + (TilesOut + 1) * Tile, cy + (TilesOut + 1) * Tile};
			tiles.push_back({grid.x0 - Reach, grid.y0 - Reach, grid.x0, grid.y1 + Reach});
			tiles.push_back({grid.x1, grid.y0 - Reach, grid.x1 + Reach, grid.y1 + Reach});
			tiles.push_back({grid.x0, grid.y0 - Reach, grid.x1, grid.y0});
			tiles.push_back({grid.x0, grid.y1, grid.x1, grid.y1 + Reach});

			for (const auto& hole : holes)
			{
				std::vector<Rect> pieces;
				for (const auto& tile : tiles)
					Subtract(tile, hole, pieces);
				tiles = std::move(pieces);
			}
			return tiles;
		}

		/// The island's interior and what other layers clear of the ground in range of the camera's tile
		const std::vector<Rect>& Holes(const world::World& world, const math::Vector3d& camera, double height)
		{
			auto& state = Current();
			double cx = std::floor(camera.x / Tile) * Tile;
			double cy = std::floor(camera.y / Tile) * Tile;
			if (state.holesWorld == &world && state.holesX == cx && state.holesY == cy)
				return state.holes;
			state.holesWorld = &world;
			state.holesX = cx;
			state.holesY = cy;
			state.holes.clear();
			const auto& island = world.interior;
			state.holes.push_back({island.min.x, island.min.y, island.max.x, island.max.y});
			double reach = world.range + Tile;
			partition::Bounds region{{cx - reach, cy - reach, height}, {cx + reach, cy + reach, height}};
			for (const auto& hole : world::GroundHoles(world, region))
			{
				if (hole.min.z <= height && hole.max.z >= height)
					state.holes.push_back({hole.min.x, hole.min.y, hole.max.x, hole.max.y});
			}
			return state.holes;
		}

		void PushNumber(const lua::Api& api, lua::lua_State* L, double value)
		{
			api.pushnumber(L, value);
		}
	}

	std::expected<void, std::string> InstallGroundRenderer(const lua::Api& api, lua::lua_State* L)
	{
		int top = api.gettop(L);
		if (api.loadstring(L, Chunk) != 0)
		{
			std::string error = api.tolstring(L, -1, nullptr) ? api.tolstring(L, -1, nullptr) : "?";
			api.settop(L, top);
			return std::unexpected(std::format("ground: {}", error));
		}
		if (lua::PCallInFrame(L, 0, 1) != 0)
		{
			std::string error = api.tolstring(L, -1, nullptr) ? api.tolstring(L, -1, nullptr) : "?";
			api.settop(L, top);
			return std::unexpected(std::format("ground: {}", error));
		}
		api.setfield(L, lua::RegistryIndex, RegistryKey);
		api.settop(L, top);
		Current() = State{};
		return {};
	}

	void PrepareGround(const lua::Api& api, lua::lua_State* L)
	{
		auto& state = Current();
		auto world = world::CurrentWorld();
		if (!world || !world->ground || state.failed)
			return;
		bool hdr = HdrEnabled(api, L);
		if (world == state.prepared && hdr == state.hdr)
			return;
		const auto& sky = hdr ? world->skyHdr : world->skyLdr;
		auto surface = world->ground->SurfaceIn({-1e300, -1e300, -1e300}, {1e300, 1e300, 1e300});
		if (!surface)
			return;
		auto light = sky ? world::OpenGroundLight(*sky, {0.0, 0.0, 1.0}) : math::Vector3d{1.0, 1.0, 1.0};
		auto texel = [hdr](double linear) {
			// HDR: linear light / 16. LDR: mathlib's lineartolightmap, gamma 2.2 with overbright 2
			double value = hdr ? linear / 16.0 : 0.5 * std::pow(std::max(linear, 0.0), 1.0 / 2.2);
			return std::clamp(std::round(value * 255.0), 0.0, 255.0);
		};

		int top = api.gettop(L);
		if (!PushFunction(api, L, "setup"))
			return;
		api.pushstring(L, surface->material.c_str());
		PushNumber(api, L, texel(light.x));
		PushNumber(api, L, texel(light.y));
		PushNumber(api, L, texel(light.z));
		api.pushboolean(L, hdr);
		if (!Call(api, L, 5, 3, "setup"))
			return api.settop(L, top);
		state.width = std::max(1.0, api.tonumber(L, -3));
		state.height = std::max(1.0, api.tonumber(L, -2));
		// whole repeats of the detail texture too, when its scale is one over a whole number
		double detailScale = api.tonumber(L, -1);
		double detailPeriod = detailScale > 0.0 ? std::round(1.0 / detailScale) : 1.0;
		state.period = detailScale > 0.0 && std::abs(detailPeriod * detailScale - 1.0) < 1e-6 ? detailPeriod : 1.0;
		api.settop(L, top);
		state.prepared = world;
		state.hdr = hdr;
		Log::Info("ground: {} lit {:.3f} {:.3f} {:.3f} ({})", surface->material, light.x, light.y, light.z, hdr ? "HDR" : "LDR");
	}

	void DrawGround(const lua::Api& api, lua::lua_State* L, bool depth, bool skybox3d)
	{
		auto& state = Current();
		auto world = world::CurrentWorld();
		if (depth || skybox3d || !world || !world->ground || world != state.prepared || state.failed)
			return;
		auto surface = world->ground->SurfaceIn({-1e300, -1e300, -1e300}, {1e300, 1e300, 1e300});
		auto camera = Camera(api, L);
		if (!surface || !camera)
			return;
		auto pieces = Pieces(*camera, Holes(*world, *camera, surface->height));

		// texture coordinates stay small near the camera: whole periods come off, the same for every piece
		double baseU = std::floor(surface->u.At(*camera) / state.width / state.period) * state.period;
		double baseV = std::floor(surface->v.At(*camera) / state.height / state.period) * state.period;

		int top = api.gettop(L);
		if (!PushFunction(api, L, "start"))
			return;
		api.pushnumber(L, static_cast<double>(pieces.size()));
		if (!Call(api, L, 1, 0, "start"))
			return api.settop(L, top);

		for (const auto& piece : pieces)
		{
			// clockwise from above, the way the engine faces a floor up
			std::array<math::Vector3d, 4> corners{{
				{piece.x0, piece.y1, surface->height},
				{piece.x1, piece.y1, surface->height},
				{piece.x1, piece.y0, surface->height},
				{piece.x0, piece.y0, surface->height},
			}};
			if (!PushFunction(api, L, "quad"))
				break;
			// world positions, as Lua's are: mesh.Position takes the frame off (client/client_lua_patch.h)
			api.pushnumber(L, surface->height);
			for (const auto& corner : corners)
			{
				api.pushnumber(L, corner.x);
				api.pushnumber(L, corner.y);
				api.pushnumber(L, surface->u.At(corner) / state.width - baseU);
				api.pushnumber(L, surface->v.At(corner) / state.height - baseV);
			}
			if (!Call(api, L, 17, 0, "quad"))
				break;
		}
		if (PushFunction(api, L, "finish"))
			Call(api, L, 0, 0, "finish");
		api.settop(L, top);
	}
}
