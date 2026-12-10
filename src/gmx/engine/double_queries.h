#pragma once

#include "gmx/math/vector.h"

#include <optional>
#include <span>
#include <utility>

// The engine's queries and traces take float Vectors and Ray_ts. A caller that has the doubles (a Lua wrapper)
// says so for the length of its call, and the partition and traces take the doubles wherever they're handed
// exactly the floats those would have become

namespace gmx::engine
{
	struct QueryRay
	{
		math::Vector3d start;
		math::Vector3d end;
		math::Vector3d mins;
		math::Vector3d maxs;
	};

	/// Ray_t's m_Start (centred in the box) and m_Delta
	struct RayDoubles
	{
		math::Vector3d start;
		math::Vector3d delta;
	};

	/// While it lives, this thread's queries take these doubles for their floats
	class [[nodiscard]] DoubleQuery
	{
	public:
		explicit DoubleQuery(std::span<const math::Vector3d> points);
		explicit DoubleQuery(const QueryRay& ray);
		/// Floats a caller works out itself from its arguments, and the doubles they stand for
		explicit DoubleQuery(std::span<const std::pair<math::Vector3f, math::Vector3d>> mapped);
		~DoubleQuery();
		DoubleQuery(const DoubleQuery&) = delete;
		DoubleQuery& operator=(const DoubleQuery&) = delete;

	private:
		std::size_t points_ = 0;
		std::size_t rays_ = 0;
		std::size_t mapped_ = 0;
	};

	/// While it lives, this thread's engine queries are made relative to origin (a far player's movement), and what
	/// traces give back is relative to it too
	class [[nodiscard]] QueryFrame
	{
	public:
		explicit QueryFrame(const math::Vector3d& origin);
		~QueryFrame();
		QueryFrame(const QueryFrame&) = delete;
		QueryFrame& operator=(const QueryFrame&) = delete;

	private:
		std::optional<math::Vector3d> outer_;
	};

	/// Queries in world space again for a while, as Lua's are
	class [[nodiscard]] AbsoluteQueries
	{
	public:
		AbsoluteQueries();
		~AbsoluteQueries();
		AbsoluteQueries(const AbsoluteQueries&) = delete;
		AbsoluteQueries& operator=(const AbsoluteQueries&) = delete;

	private:
		std::optional<math::Vector3d> outer_;
	};

	/// While it lives, this thread runs the server's code: the client's frame isn't its frame. The game runs its own
	/// server (singleplayer, listen) on the client's thread, which is relative to the client frame the rest of the time
	class [[nodiscard]] ServerScope
	{
	public:
		ServerScope();
		~ServerScope();
		ServerScope(const ServerScope&) = delete;
		ServerScope& operator=(const ServerScope&) = delete;
	};

	/// The other way: the client's code (its Lua) run from inside the server's
	class [[nodiscard]] ClientScope
	{
	public:
		ClientScope();
		~ClientScope();
		ClientScope(const ClientScope&) = delete;
		ClientScope& operator=(const ClientScope&) = delete;

	private:
		int outer_;
	};

	bool InServerScope();

	/// The current frame's origin, if this thread's queries are relative: its own frame, or else the client's, outside
	/// the server's code
	std::optional<math::Vector3d> FrameOrigin();
	/// This thread's own frame only: for what only the server asks, on whatever thread
	std::optional<math::Vector3d> ThreadFrame();

	/// Client: the whole client works relative to this, set while on a GMX server (client/client_frame_patch.h)
	void SetClientFrame(std::optional<math::Vector3d> origin);
	std::optional<math::Vector3d> ClientFrame();

	/// The double a query point stands for, or the float itself
	math::Vector3d DoublePoint(const float* v);
	/// Only if this thread registered one for it
	std::optional<math::Vector3d> RegisteredPoint(const float* v);

	/// A Ray_t's start and delta in double, if one of this thread's rays made it, or the frame's ray
	std::optional<RayDoubles> DoubleRay(const float* start, const float* delta);
}
