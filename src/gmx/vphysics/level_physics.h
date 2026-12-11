#pragma once

#include "gmx/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// A GMX map's world (level/level.h) in this process's physics environment, each object's collision made the first time
// it's placed: its pieces as convex hulls, one static object per tile, contents and surface, its colliding meshes as a
// triangle soup per tile and surface, and its heightfield as a triangle soup per column, every few samples where it's deep
// under a sea. Each object is made at its tile's corner, so its shapes are small floats.
// Its solid instances are static objects of their models' first collision solid (the .phy's), as the engine makes a
// static prop's, and traces meet them through vphysics as they meet stock static props.
// A sea is static boxes from its bottom to its surface, a stock map's extent across at most, over the parts of its rectangle
// where the ground dips under it and around what the map has. Each is a fluid as vbsp writes a water volume's (surfaceprop
// water, damping 0.01, the sea's contents), floating what's in it.
// A server has those around its players and its awake objects, by 4,096-unit cells: within 4 cells made a few a tick,
// past 6 let go without waking what lies on them. Before each step, what an awake object can reach in it (its radius,
// twice what its speed carries it, and a margin) is made at once if it isn't yet, so nothing moves where the map's
// objects aren't. Collision let go is kept, about a million triangles of it, the longest let go freed first. With
// -gmx_all_collision a server has all of them.
// A client in a game has only those within 65,536 units of its player on either axis, made and let go a few a frame as it
// moves on, and its moving objects out of that reach sleep. On both, a sea stays once it's made. Both are in world space
// (client_world.h)

namespace gmx::vphysics
{
	inline constexpr std::string_view AllCollisionOption = "-gmx_all_collision";

	/// Main thread, once a frame: the server's environment, its players where they are in the world
	void UpdateLevelPhysics(std::span<const math::Vector3d> players);
	/// The client's: where its player is in the world, when it's in a game
	void UpdateClientLevelPhysics(const std::optional<math::Vector3d>& player = std::nullopt);
	void UpdateLevelPhysics(bool client, const std::optional<math::Vector3d>& player, std::span<const math::Vector3d> players);
	/// Where the client keeps its environment, which the server's isn't
	void SetClientEnvironment(void* const* global);

	/// The current map's models' collision, loaded once per map for the whole process
	class InstanceShapes
	{
	public:
		InstanceShapes() = default;
		~InstanceShapes();
		InstanceShapes(const InstanceShapes&) = delete;
		InstanceShapes& operator=(const InstanceShapes&) = delete;

		/// The model's first solid, null when it has none
		const void* Collide(std::uint32_t model) const { return model < models_.size() ? models_[model].collide : nullptr; }
		/// Its surface data index
		int Surface(std::uint32_t model) const { return model < models_.size() ? models_[model].surface : 0; }

	private:
		friend std::shared_ptr<const InstanceShapes> LevelInstanceShapes();

		struct Model
		{
			/// vcollide_t, as VCollideLoad fills it
			alignas(8) std::byte vcollide[0x20]{};
			void* collide = nullptr;
			int surface = 0;
		};
		std::vector<Model> models_;
	};

	/// The current map's, loaded the first time it's asked for. Null without a GMX map or vphysics. Any thread
	std::shared_ptr<const InstanceShapes> LevelInstanceShapes();

	/// IPhysicsCollision::TraceBox(const Ray_t&, const CPhysCollide*, origin, angles, trace_t*): ray and trace as the engine
	/// lays them out, the collide at the origin
	void TraceCollide(const std::byte* ray, const void* collide, const math::Vector3f& angles, std::byte* trace);
}
