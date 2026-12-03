#include "gmx/gpu/bvh.h"

#include <algorithm>
#include <array>
#include <future>
#include <cmath>
#include <limits>

namespace gmx::gpu
{
	namespace
	{
		using math::Vector3f;

		Vector3f Sub(const Vector3f& a, const Vector3f& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
		Vector3f Cross(const Vector3f& a, const Vector3f& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
		float Dot(const Vector3f& a, const Vector3f& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

		constexpr int Bins = 12;
		constexpr std::uint32_t LeafSize = 4;
		/// Subtrees this shallow and this big are built two at a time
		constexpr int ParallelDepth = 4;
		constexpr std::uint32_t ParallelCount = 4096;

		struct Box
		{
			math::Vector3f min{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
			math::Vector3f max{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

			void Grow(const math::Vector3f& p)
			{
				min = {std::min(min.x, p.x), std::min(min.y, p.y), std::min(min.z, p.z)};
				max = {std::max(max.x, p.x), std::max(max.y, p.y), std::max(max.z, p.z)};
			}

			void Grow(const Box& b)
			{
				if (b.min.x > b.max.x)
					return;
				Grow(b.min);
				Grow(b.max);
			}

			float Area() const
			{
				if (min.x > max.x)
					return 0.0f;
				auto d = Sub(max, min);
				return d.x * d.y + d.y * d.z + d.z * d.x;
			}
		};

		float Axis(const math::Vector3f& v, int axis)
		{
			return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
		}

		struct Builder
		{
			std::vector<Box> boxes;
			std::vector<math::Vector3f> centres;
			std::vector<std::uint32_t> order;

			Box BoundsOf(std::uint32_t first, std::uint32_t count) const
			{
				Box box;
				for (auto i = first; i < first + count; ++i)
					box.Grow(boxes[order[i]]);
				return box;
			}

			std::vector<BvhNode> Subtree(std::uint32_t first, std::uint32_t count, int depth)
			{
				std::vector<BvhNode> nodes(1);
				Build(nodes, 0, first, count, depth);
				return nodes;
			}

			/// left and right's roots as node's children, side by side, then the rest of them
			static void Join(std::vector<BvhNode>& nodes, std::uint32_t node, const std::vector<BvhNode>& left, const std::vector<BvhNode>& right)
			{
				auto base = static_cast<std::uint32_t>(nodes.size());
				auto leftSize = static_cast<std::uint32_t>(left.size());
				auto place = [&](const std::vector<BvhNode>& side, std::uint32_t root, std::uint32_t rest) {
					auto at = [&](std::uint32_t i) { return i == 0 ? root : rest + i - 1; };
					for (std::uint32_t i = 0; i < side.size(); ++i)
					{
						auto copy = side[i];
						if (copy.count == 0)
							copy.first = at(copy.first);
						nodes[at(i)] = copy;
					}
				};
				nodes.resize(base + left.size() + right.size());
				place(left, base, base + 2);
				place(right, base + 1, base + 2 + leftSize - 1);
				nodes[node].first = base;
				nodes[node].count = 0;
			}

			void Build(std::vector<BvhNode>& nodes, std::uint32_t node, std::uint32_t first, std::uint32_t count, int depth)
			{
				auto box = BoundsOf(first, count);
				nodes[node].min = box.min;
				nodes[node].max = box.max;
				if (count <= LeafSize)
				{
					nodes[node].first = first;
					nodes[node].count = count;
					return;
				}
				Box centreBox;
				for (auto i = first; i < first + count; ++i)
					centreBox.Grow(centres[order[i]]);

				// the cheapest split by SAH over binned centres on any axis
				float best = std::numeric_limits<float>::max();
				int bestAxis = -1;
				int bestBin = 0;
				for (int axis = 0; axis < 3; ++axis)
				{
					float low = Axis(centreBox.min, axis), high = Axis(centreBox.max, axis);
					if (!(high > low))
						continue;
					std::array<Box, Bins> binBoxes{};
					std::array<std::uint32_t, Bins> binCounts{};
					float scale = Bins / (high - low);
					for (auto i = first; i < first + count; ++i)
					{
						int bin = std::min(Bins - 1, static_cast<int>((Axis(centres[order[i]], axis) - low) * scale));
						binBoxes[static_cast<std::size_t>(bin)].Grow(boxes[order[i]]);
						++binCounts[static_cast<std::size_t>(bin)];
					}
					std::array<float, Bins - 1> leftCost{};
					Box left;
					std::uint32_t leftCount = 0;
					for (int b = 0; b < Bins - 1; ++b)
					{
						left.Grow(binBoxes[static_cast<std::size_t>(b)]);
						leftCount += binCounts[static_cast<std::size_t>(b)];
						leftCost[static_cast<std::size_t>(b)] = left.Area() * static_cast<float>(leftCount);
					}
					Box right;
					std::uint32_t rightCount = 0;
					for (int b = Bins - 1; b > 0; --b)
					{
						right.Grow(binBoxes[static_cast<std::size_t>(b)]);
						rightCount += binCounts[static_cast<std::size_t>(b)];
						float cost = leftCost[static_cast<std::size_t>(b - 1)] + right.Area() * static_cast<float>(rightCount);
						if (cost < best && rightCount > 0 && rightCount < count)
						{
							best = cost;
							bestAxis = axis;
							bestBin = b;
						}
					}
				}

				std::uint32_t middle = first + count / 2;
				if (bestAxis >= 0)
				{
					float low = Axis(centreBox.min, bestAxis), high = Axis(centreBox.max, bestAxis);
					float scale = Bins / (high - low);
					auto split = std::partition(order.begin() + first, order.begin() + first + count, [&](std::uint32_t t) {
						return std::min(Bins - 1, static_cast<int>((Axis(centres[t], bestAxis) - low) * scale)) < bestBin;
					});
					middle = static_cast<std::uint32_t>(split - order.begin());
				}
				if (middle == first || middle == first + count)
					middle = first + count / 2;

				// the halves of big ones on threads of their own
				if (depth < ParallelDepth && count >= ParallelCount)
				{
					auto right = std::async(std::launch::async, [&, middle] { return Subtree(middle, first + count - middle, depth + 1); });
					auto left = Subtree(first, middle - first, depth + 1);
					Join(nodes, node, left, right.get());
					return;
				}
				auto child = static_cast<std::uint32_t>(nodes.size());
				nodes.emplace_back();
				nodes.emplace_back();
				nodes[node].first = child;
				nodes[node].count = 0;
				Build(nodes, child, first, middle - first, depth + 1);
				Build(nodes, child + 1, middle, first + count - middle, depth + 1);
			}
		};

		bool HitsBox(const BvhNode& node, const math::Vector3f& origin, const math::Vector3f& inverse, float maxDistance, float& entry)
		{
			float t0 = 0.0f, t1 = maxDistance;
			for (int axis = 0; axis < 3; ++axis)
			{
				float a = (Axis(node.min, axis) - Axis(origin, axis)) * Axis(inverse, axis);
				float b = (Axis(node.max, axis) - Axis(origin, axis)) * Axis(inverse, axis);
				t0 = std::max(t0, std::min(a, b));
				t1 = std::min(t1, std::max(a, b));
			}
			entry = t0;
			return t0 <= t1;
		}
	}

	Bvh BuildBvh(std::span<const math::Vector3f> corners)
	{
		Bvh bvh;
		auto count = static_cast<std::uint32_t>(corners.size() / 3);
		if (count == 0)
			return bvh;
		Builder builder;
		builder.boxes.resize(count);
		builder.centres.resize(count);
		builder.order.resize(count);
		for (std::uint32_t t = 0; t < count; ++t)
		{
			for (int k = 0; k < 3; ++k)
				builder.boxes[t].Grow(corners[t * 3 + static_cast<std::uint32_t>(k)]);
			const auto& box = builder.boxes[t];
			builder.centres[t] = {(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f, (box.min.z + box.max.z) * 0.5f};
			builder.order[t] = t;
		}
		bvh.nodes = builder.Subtree(0, count, 0);
		bvh.triangles.reserve(count);
		for (auto t : builder.order)
		{
			const auto& a = corners[t * 3];
			bvh.triangles.push_back({a, t, Sub(corners[t * 3 + 1], a), 0, Sub(corners[t * 3 + 2], a), 0});
		}
		return bvh;
	}

	std::optional<BvhHit> Closest(const Bvh& bvh, const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance,
		std::uint32_t skipFrom)
	{
		if (bvh.nodes.empty())
			return std::nullopt;
		math::Vector3f inverse{1.0f / direction.x, 1.0f / direction.y, 1.0f / direction.z};
		std::optional<BvhHit> best;
		float reach = maxDistance;
		std::array<std::uint32_t, 64> stack{};
		int top = 0;
		stack[top++] = 0;
		while (top > 0)
		{
			const auto& node = bvh.nodes[stack[--top]];
			float entry = 0.0f;
			if (!HitsBox(node, origin, inverse, reach, entry))
				continue;
			if (node.count == 0)
			{
				stack[top++] = node.first;
				stack[top++] = node.first + 1;
				continue;
			}
			for (auto i = node.first; i < node.first + node.count; ++i)
			{
				const auto& tri = bvh.triangles[i];
				if (tri.index >= skipFrom)
					continue;
				auto p = Cross(direction, tri.ac);
				float det = Dot(tri.ab, p);
				if (det == 0.0f)
					continue;
				float inv = 1.0f / det;
				auto s = Sub(origin, tri.a);
				float u = Dot(s, p) * inv;
				if (u < 0.0f || u > 1.0f)
					continue;
				auto q = Cross(s, tri.ab);
				float v = Dot(direction, q) * inv;
				if (v < 0.0f || u + v > 1.0f)
					continue;
				float t = Dot(tri.ac, q) * inv;
				if (t > 0.0f && t < reach)
				{
					reach = t;
					best = BvhHit{t, tri.index};
				}
			}
		}
		return best;
	}
}
