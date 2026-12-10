#pragma once

#include "gmx/math/vector.h"

#include <cstddef>
#include <optional>
#include <span>

#if defined(_MSC_VER)
#include <intrin.h>
/// Where the function this is in returns to
#define GMX_CALLER() _ReturnAddress()
#else
#define GMX_CALLER() __builtin_return_address(0)
#endif

// The game client's physics environment is in world space like the server's, its objects where they are in the world.
// What the client's code hands vphysics and gets back is relative to the client frame (engine/double_queries.h), as the
// client's entities are: the position calls of the client's objects are moved by the frame on the way in and out, so the
// frame moving doesn't move them. vphysics' own calls to them stay in the world: it mixes what they give with IVP's

namespace gmx::vphysics
{
	/// The client's environment and the objects it has now. Null for none. Main thread
	void TrackClientEnvironment(void* environment);

	/// From the creation and deletion hooks. Any thread
	void NoteObjectCreated(void* environment, const void* object);
	void NoteObjectDestroyed(const void* object);

	bool IsClientEnvironment(const void* environment);
	bool IsClientObject(const void* object);

	/// vphysics.dll's code, whose calls aren't the game's
	void SetVPhysicsCode(std::span<const std::byte> code);
	bool FromVPhysics(const void* caller);

	/// The client frame an object of the client's environment is relative to, for a call from caller (GMX_CALLER()).
	/// Nullopt for others, for vphysics' own calls, and while the frame is at the origin. Any thread
	std::optional<math::Vector3d> ClientObjectFrame(const void* object, const void* caller = nullptr);

	/// The client frame while the client's environment is tracked and the frame is off the origin
	std::optional<math::Vector3d> ClientWorldFrame();

	/// While it lives, objects this thread makes in the client's environment stay where they're given, in the world
	class [[nodiscard]] WorldPlacement
	{
	public:
		WorldPlacement();
		~WorldPlacement();
		WorldPlacement(const WorldPlacement&) = delete;
		WorldPlacement& operator=(const WorldPlacement&) = delete;

	private:
		bool outer_;
	};

	bool InWorldPlacement();
}
