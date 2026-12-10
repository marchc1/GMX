#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>

// The engine clips a trace against each entity with the entity's float origin and matrix: 1024-unit steps at 2^33.
// Against a far entity whose owner can put it at the origin for a moment, the clip runs there with the ray given
// relative to the double origin, then the trace is put back into world space. What's clipped is a fraction and a
// normal, the same wherever the pair is.
// Outside the map's bounds there's no world: stock already finds none there for a ray with a length, but far out a
// ray can be shorter than a float step and comes to the BSP as a point in its solid outside. A point out there is
// empty too, and on a GMX world so is every point of the stub map

namespace gmx::engine
{
	/// Puts a collideable's entity at the origin, giving its double origin and whether its hitboxes are posed there
	/// too. False if it can't or needn't
	using CollideableToOriginFn = bool (*)(void* collideable, math::Vector3d* origin, bool* hitboxes);
	/// Puts it back
	using CollideableBackFn = void (*)(void* collideable);

	void SetCollideableMover(CollideableToOriginFn toOrigin, CollideableBackFn back);

	/// While one lives on a thread, a world trace there through a GMX map that hits nothing ends in the sky (SURF_SKY).
	/// The map is open above, and the engine's test for the sun reaching a model looks for the sky
	class SkyOnMiss
	{
	public:
		SkyOnMiss();
		~SkyOnMiss();
		SkyOnMiss(const SkyOnMiss&) = delete;
		SkyOnMiss& operator=(const SkyOnMiss&) = delete;
	};

	struct TraceSites
	{
		/// CEngineTraceServer::ClipRayToCollideable
		std::uintptr_t clipRayToCollideable = 0;
		/// CM_BoxTrace, the world part of TraceRay, and CM_ClearTrace
		std::uintptr_t boxTrace = 0;
		std::uintptr_t clearTrace = 0;
		/// CM_PointContents, the world part of GetPointContents
		std::uintptr_t pointContents = 0;

		static std::expected<TraceSites, std::string> Locate(const ModuleImage& image);
	};

	/// Whose traces: the server's, the client's (only the world's part, relative to the client frame, and stock without
	/// one), or both in one process, the client's being what runs outside the server's code (engine/double_queries.h)
	enum class TraceRole
	{
		Server,
		Client,
		Both,
	};

	class TracePatch final : public Patch
	{
	public:
		explicit TracePatch(TraceRole role = TraceRole::Server) : role_(role) {}

		std::string_view Name() const override
		{
			switch (role_)
			{
			case TraceRole::Client:
				return "engine client world traces";
			case TraceRole::Both:
				return "engine client world and server relative traces";
			default:
				return "engine relative traces";
			}
		}
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;

	private:
		TraceRole role_;
	};
}
