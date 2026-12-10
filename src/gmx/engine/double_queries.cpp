#include "gmx/engine/double_queries.h"

#include "gmx/mirror/mirror.h"

#include <array>
#include <atomic>
#include <utility>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		thread_local std::vector<math::Vector3d> points;
		thread_local std::vector<QueryRay> rays;
		thread_local std::vector<std::pair<math::Vector3f, math::Vector3d>> mapped;
		thread_local std::optional<math::Vector3d> frame;
		/// ServerScopes alive on this thread
		thread_local int serverDepth = 0;

		/// Read from any thread, written between frames: two slots, so a reader never sees half a write
		struct ClientFrameSlots
		{
			std::array<math::Vector3d, 2> slots;
			std::atomic<int> current = -1;
		};

		ClientFrameSlots& Client()
		{
			static ClientFrameSlots client;
			return client;
		}

		math::Vector3f FloatsOf(const float* v)
		{
			return {v[0], v[1], v[2]};
		}

		/// Ray_t::Init in float, as the game makes it from the floats it's given
		struct FloatRay
		{
			math::Vector3f start;
			math::Vector3f delta;
		};

		FloatRay AsGameMakesIt(const QueryRay& ray)
		{
			auto start = mirror::Narrow(ray.start);
			auto end = mirror::Narrow(ray.end);
			auto mins = mirror::Narrow(ray.mins);
			auto maxs = mirror::Narrow(ray.maxs);
			auto axis = [](float s, float e, float lo, float hi) {
				float offset = (lo + hi) * 0.5f;
				return std::pair{s + offset, e - s};
			};
			auto [x, dx] = axis(start.x, end.x, mins.x, maxs.x);
			auto [y, dy] = axis(start.y, end.y, mins.y, maxs.y);
			auto [z, dz] = axis(start.z, end.z, mins.z, maxs.z);
			return FloatRay{.start = {x, y, z}, .delta = {dx, dy, dz}};
		}
	}

	DoubleQuery::DoubleQuery(std::span<const math::Vector3d> given) : points_(given.size())
	{
		points.insert(points.end(), given.begin(), given.end());
	}

	DoubleQuery::DoubleQuery(const QueryRay& ray) : rays_(1)
	{
		rays.push_back(ray);
	}

	DoubleQuery::DoubleQuery(std::span<const std::pair<math::Vector3f, math::Vector3d>> given) : mapped_(given.size())
	{
		mapped.insert(mapped.end(), given.begin(), given.end());
	}

	DoubleQuery::~DoubleQuery()
	{
		points.resize(points.size() - points_);
		rays.resize(rays.size() - rays_);
		mapped.resize(mapped.size() - mapped_);
	}

	QueryFrame::QueryFrame(const math::Vector3d& origin) : outer_(frame)
	{
		frame = origin;
	}

	QueryFrame::~QueryFrame()
	{
		frame = outer_;
	}

	AbsoluteQueries::AbsoluteQueries() : outer_(frame)
	{
		frame.reset();
	}

	AbsoluteQueries::~AbsoluteQueries()
	{
		frame = outer_;
	}

	ServerScope::ServerScope()
	{
		++serverDepth;
	}

	ServerScope::~ServerScope()
	{
		--serverDepth;
	}

	ClientScope::ClientScope() : outer_(serverDepth)
	{
		serverDepth = 0;
	}

	ClientScope::~ClientScope()
	{
		serverDepth = outer_;
	}

	bool InServerScope()
	{
		return serverDepth > 0;
	}

	std::optional<math::Vector3d> FrameOrigin()
	{
		if (frame)
			return frame;
		if (serverDepth > 0)
			return std::nullopt;
		return ClientFrame();
	}

	std::optional<math::Vector3d> ThreadFrame()
	{
		return frame;
	}

	void SetClientFrame(std::optional<math::Vector3d> origin)
	{
		auto& client = Client();
		if (!origin)
		{
			client.current.store(-1, std::memory_order_release);
			return;
		}
		int next = client.current.load(std::memory_order_relaxed) == 0 ? 1 : 0;
		client.slots[next] = *origin;
		client.current.store(next, std::memory_order_release);
	}

	std::optional<math::Vector3d> ClientFrame()
	{
		auto& client = Client();
		int current = client.current.load(std::memory_order_acquire);
		if (current < 0)
			return std::nullopt;
		return client.slots[current];
	}

	std::optional<math::Vector3d> RegisteredPoint(const float* v)
	{
		auto given = FloatsOf(v);
		for (auto i = points.size(); i-- > 0;)
		{
			if (mirror::SameBits(mirror::Narrow(points[i]), given))
				return points[i];
		}
		for (auto i = mapped.size(); i-- > 0;)
		{
			if (mirror::SameBits(mapped[i].first, given))
				return mapped[i].second;
		}
		return std::nullopt;
	}

	math::Vector3d DoublePoint(const float* v)
	{
		if (auto registered = RegisteredPoint(v))
			return *registered;
		return math::Vector3d(FloatsOf(v)) + FrameOrigin().value_or(math::Vector3d{});
	}

	std::optional<RayDoubles> DoubleRay(const float* start, const float* delta)
	{
		auto givenStart = FloatsOf(start);
		auto givenDelta = FloatsOf(delta);
		for (auto i = rays.size(); i-- > 0;)
		{
			auto made = AsGameMakesIt(rays[i]);
			if (mirror::SameBits(made.start, givenStart) && mirror::SameBits(made.delta, givenDelta))
			{
				const auto& ray = rays[i];
				return RayDoubles{.start = ray.start + (ray.mins + ray.maxs) * 0.5, .delta = ray.end - ray.start};
			}
		}
		if (auto origin = FrameOrigin())
			return RayDoubles{.start = math::Vector3d(givenStart) + *origin, .delta = math::Vector3d(givenDelta)};
		return std::nullopt;
	}
}
