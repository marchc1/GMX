#include "gmx/world/ray_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace gmx::world
{
	namespace
	{
		using math::Vector3f;

		Vector3f Sub(const Vector3f& a, const Vector3f& b)
		{
			return {a.x - b.x, a.y - b.y, a.z - b.z};
		}

		Vector3f Cross(const Vector3f& a, const Vector3f& b)
		{
			return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
		}

		float Dot(const Vector3f& a, const Vector3f& b)
		{
			return a.x * b.x + a.y * b.y + a.z * b.z;
		}

		float Axis(const Vector3f& v, int axis)
		{
			return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
		}

		struct Box
		{
			Vector3f mins{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
			Vector3f maxs{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

			void Add(const Vector3f& p)
			{
				mins = {std::min(mins.x, p.x), std::min(mins.y, p.y), std::min(mins.z, p.z)};
				maxs = {std::max(maxs.x, p.x), std::max(maxs.y, p.y), std::max(maxs.z, p.z)};
			}

			void Add(const Box& b)
			{
				Add(b.mins);
				Add(b.maxs);
			}

			float Area() const
			{
				if (maxs.x < mins.x)
					return 0.0f;
				auto d = Sub(maxs, mins);
				return 2.0f * (d.x * d.y + d.y * d.z + d.z * d.x);
			}
		};

		struct Build
		{
			std::vector<Box> bounds;
			std::vector<Vector3f> centres;
			std::vector<std::uint32_t> order;
		};

		constexpr int Bins = 16;
		constexpr std::uint32_t LeafSize = 4;
	}

	RayScene::RayScene(std::span<const Vector3f> corners)
	{
		auto count = corners.size() / 3;
		triangles_.reserve(count);
		Build build;
		build.bounds.reserve(count);
		build.centres.reserve(count);
		for (std::size_t i = 0; i < count; ++i)
		{
			const auto& a = corners[i * 3];
			const auto& b = corners[i * 3 + 1];
			const auto& c = corners[i * 3 + 2];
			triangles_.push_back({a, Sub(b, a), Sub(c, a), static_cast<std::uint32_t>(i)});
			Box box;
			box.Add(a);
			box.Add(b);
			box.Add(c);
			build.bounds.push_back(box);
			build.centres.push_back({(box.mins.x + box.maxs.x) * 0.5f, (box.mins.y + box.maxs.y) * 0.5f, (box.mins.z + box.maxs.z) * 0.5f});
		}
		build.order.resize(count);
		std::iota(build.order.begin(), build.order.end(), 0u);
		if (count == 0)
			return;

		// a node's two children side by side
		struct Range
		{
			std::uint32_t node;
			std::uint32_t begin;
			std::uint32_t end;
		};
		std::vector<Range> pending;
		nodes_.push_back({});
		pending.push_back({0, 0, static_cast<std::uint32_t>(count)});
		while (!pending.empty())
		{
			auto [node, begin, end] = pending.back();
			pending.pop_back();
			Box box;
			Box centres;
			for (auto i = begin; i < end; ++i)
			{
				box.Add(build.bounds[build.order[i]]);
				centres.Add(build.centres[build.order[i]]);
			}
			nodes_[node].mins = box.mins;
			nodes_[node].maxs = box.maxs;
			auto n = end - begin;

			// the axis and bin boundary with the lowest surface area cost
			int bestAxis = -1;
			int bestSplit = 0;
			float bestCost = std::numeric_limits<float>::max();
			if (n > LeafSize)
			{
				for (int axis = 0; axis < 3; ++axis)
				{
					float lo = Axis(centres.mins, axis);
					float extent = Axis(centres.maxs, axis) - lo;
					if (extent <= 0.0f)
						continue;
					std::array<Box, Bins> binBoxes{};
					std::array<std::uint32_t, Bins> binCounts{};
					for (auto i = begin; i < end; ++i)
					{
						auto t = build.order[i];
						int bin = std::min(Bins - 1, static_cast<int>((Axis(build.centres[t], axis) - lo) / extent * Bins));
						binBoxes[bin].Add(build.bounds[t]);
						++binCounts[bin];
					}
					std::array<float, Bins> rightCost{};
					Box right;
					std::uint32_t rightCount = 0;
					for (int b = Bins - 1; b > 0; --b)
					{
						right.Add(binBoxes[b]);
						rightCount += binCounts[b];
						rightCost[b] = right.Area() * static_cast<float>(rightCount);
					}
					Box left;
					std::uint32_t leftCount = 0;
					for (int b = 0; b < Bins - 1; ++b)
					{
						left.Add(binBoxes[b]);
						leftCount += binCounts[b];
						float cost = left.Area() * static_cast<float>(leftCount) + rightCost[b + 1];
						if (leftCount > 0 && leftCount < n && cost < bestCost)
						{
							bestCost = cost;
							bestAxis = axis;
							bestSplit = b;
						}
					}
				}
			}
			if (bestAxis < 0 || bestCost >= box.Area() * static_cast<float>(n))
			{
				// a leaf: no split pays (or too few to split)
				if (bestAxis < 0 || n <= LeafSize * 4)
				{
					nodes_[node].offset = begin;
					nodes_[node].count = n;
					continue;
				}
			}
			float lo = Axis(centres.mins, bestAxis);
			float extent = Axis(centres.maxs, bestAxis) - lo;
			auto middle = std::partition(build.order.begin() + begin, build.order.begin() + end, [&](std::uint32_t t) {
				int bin = std::min(Bins - 1, static_cast<int>((Axis(build.centres[t], bestAxis) - lo) / extent * Bins));
				return bin <= bestSplit;
			});
			auto split = static_cast<std::uint32_t>(middle - build.order.begin());
			auto first = static_cast<std::uint32_t>(nodes_.size());
			nodes_.push_back({});
			auto second = static_cast<std::uint32_t>(nodes_.size());
			nodes_.push_back({});
			nodes_[node].offset = first;
			nodes_[node].count = 0;
			// first child built before the second
			pending.push_back({second, split, end});
			pending.push_back({first, begin, split});
		}

		// leaves index triangles in build order
		std::vector<Triangle> ordered;
		ordered.reserve(count);
		for (auto t : build.order)
			ordered.push_back(triangles_[t]);
		triangles_ = std::move(ordered);
	}

	template <bool AnyHit>
	std::optional<RayHit> RayScene::Trace(const Vector3f& origin, const Vector3f& direction, float maxDistance) const
	{
		if (nodes_.empty())
			return std::nullopt;
		auto inverse = [](float d) { return d != 0.0f ? 1.0f / d : std::numeric_limits<float>::max(); };
		Vector3f inv{inverse(direction.x), inverse(direction.y), inverse(direction.z)};
		auto enter = [&](const Node& n, float limit, float& near) {
			float t0x = (n.mins.x - origin.x) * inv.x, t1x = (n.maxs.x - origin.x) * inv.x;
			float t0y = (n.mins.y - origin.y) * inv.y, t1y = (n.maxs.y - origin.y) * inv.y;
			float t0z = (n.mins.z - origin.z) * inv.z, t1z = (n.maxs.z - origin.z) * inv.z;
			float lo = std::max({std::min(t0x, t1x), std::min(t0y, t1y), std::min(t0z, t1z), 0.0f});
			float hi = std::min({std::max(t0x, t1x), std::max(t0y, t1y), std::max(t0z, t1z), limit});
			near = lo;
			return lo <= hi;
		};

		std::optional<RayHit> best;
		float limit = maxDistance;
		std::uint32_t stack[128];
		int top = 0;
		stack[top++] = 0;
		while (top > 0)
		{
			const auto& node = nodes_[stack[--top]];
			float near;
			if (!enter(node, limit, near))
				continue;
			if (node.count > 0)
			{
				for (auto i = node.offset; i < node.offset + node.count; ++i)
				{
					const auto& tri = triangles_[i];
					auto p = Cross(direction, tri.edge2);
					float det = Dot(tri.edge1, p);
					if (std::abs(det) < 1e-12f)
						continue;
					float invDet = 1.0f / det;
					auto s = Sub(origin, tri.a);
					float u = Dot(s, p) * invDet;
					if (u < 0.0f || u > 1.0f)
						continue;
					auto q = Cross(s, tri.edge1);
					float v = Dot(direction, q) * invDet;
					if (v < 0.0f || u + v > 1.0f)
						continue;
					float t = Dot(tri.edge2, q) * invDet;
					if (t <= 0.0f || t >= limit)
						continue;
					if constexpr (AnyHit)
						return RayHit{t, tri.index};
					limit = t;
					best = RayHit{t, tri.index};
				}
				continue;
			}
			// nearer child last, so it's popped first
			auto firstIndex = node.offset;
			auto secondIndex = node.offset + 1;
			float nearFirst, nearSecond;
			bool hitFirst = enter(nodes_[firstIndex], limit, nearFirst);
			bool hitSecond = enter(nodes_[secondIndex], limit, nearSecond);
			if (top + 2 > 128)
				continue;
			if (hitFirst && hitSecond)
			{
				if (nearFirst < nearSecond)
				{
					stack[top++] = secondIndex;
					stack[top++] = firstIndex;
				}
				else
				{
					stack[top++] = firstIndex;
					stack[top++] = secondIndex;
				}
			}
			else if (hitFirst)
				stack[top++] = firstIndex;
			else if (hitSecond)
				stack[top++] = secondIndex;
		}
		return best;
	}

	bool RayScene::Occluded(const Vector3f& origin, const Vector3f& direction, float maxDistance) const
	{
		return Trace<true>(origin, direction, maxDistance).has_value();
	}

	std::optional<RayHit> RayScene::Closest(const Vector3f& origin, const Vector3f& direction, float maxDistance) const
	{
		return Trace<false>(origin, direction, maxDistance);
	}
}
