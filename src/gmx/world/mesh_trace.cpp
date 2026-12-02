#include "gmx/world/mesh_trace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace gmx::world
{
	namespace
	{
		constexpr std::uint32_t LeafTriangles = 4;

		/// Separating axes: the box's sides, the triangle's plane, and each box axis across each edge
		std::optional<MeshHit> SweepTriangle(const std::array<math::Vector3d, 3>& v, const math::Vector3d& start,
			const math::Vector3d& delta, const math::Vector3d& extents)
		{
			auto face = math::Cross(v[2] - v[0], v[1] - v[0]);
			double area = math::Length(face);
			if (!(area > 0.0))
				return std::nullopt;
			auto normal = face / area;

			std::array<math::Vector3d, 13> axes;
			std::size_t count = 0;
			axes[count++] = normal;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				math::Vector3d unit{};
				unit[axis] = 1.0;
				axes[count++] = unit;
				for (std::size_t e = 0; e < 3; ++e)
				{
					auto across = math::Cross(unit, v[(e + 1) % 3] - v[e]);
					double length = math::Length(across);
					if (length > 1e-9 * (1.0 + math::Length(v[(e + 1) % 3] - v[e])))
						axes[count++] = across / length;
				}
			}

			double enter = -std::numeric_limits<double>::infinity();
			double leave = std::numeric_limits<double>::infinity();
			math::Vector3d entered = normal;
			for (std::size_t a = 0; a < count; ++a)
			{
				const auto& axis = axes[a];
				double low = math::Dot(axis, v[0]);
				double high = low;
				for (std::size_t k = 1; k < 3; ++k)
				{
					double d = math::Dot(axis, v[k]);
					low = std::min(low, d);
					high = std::max(high, d);
				}
				double reach = extents.x * std::abs(axis.x) + extents.y * std::abs(axis.y) + extents.z * std::abs(axis.z);
				low -= reach;
				high += reach;
				double at = math::Dot(axis, start);
				double speed = math::Dot(axis, delta);
				if (std::abs(speed) < 1e-12)
				{
					// touching counts: a ray along an edge two triangles share hits them
					double touch = 1e-9 * (1.0 + std::abs(at));
					if (at < low - touch || at > high + touch)
						return std::nullopt;
					continue;
				}
				double t0 = (low - at) / speed;
				double t1 = (high - at) / speed;
				if (t0 > t1)
					std::swap(t0, t1);
				if (t0 > enter)
				{
					enter = t0;
					entered = speed > 0.0 ? -axis : axis;
				}
				leave = std::min(leave, t1);
				if (enter > leave)
					return std::nullopt;
			}
			if (enter > 1.0 || leave < 0.0)
				return std::nullopt;

			MeshHit hit;
			if (enter < 0.0)
			{
				// already in it: solid unless moving out the side it's on
				auto side = math::Dot(normal, start - v[0]) >= 0.0 ? normal : -normal;
				if (math::Dot(delta, side) > 0.0)
					return std::nullopt;
				hit.fraction = 0.0;
				hit.normal = side;
				hit.distance = math::Dot(side, v[0]);
				hit.startSolid = true;
				return hit;
			}
			hit.normal = entered;
			double closing = -math::Dot(entered, delta);
			hit.fraction = closing > 0.0 ? std::max(0.0, enter - TraceEpsilon / closing) : enter;
			hit.distance = std::max({math::Dot(entered, v[0]), math::Dot(entered, v[1]), math::Dot(entered, v[2])});
			return hit;
		}

		/// Where the box first touches bounds along the sweep, nullopt if it doesn't before limit
		std::optional<double> Entering(const partition::Bounds& bounds, const math::Vector3d& start, const math::Vector3d& delta,
			const math::Vector3d& extents, double limit)
		{
			double enter = 0.0;
			double leave = limit;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				double low = bounds.min[axis] - extents[axis];
				double high = bounds.max[axis] + extents[axis];
				if (std::abs(delta[axis]) < 1e-12)
				{
					if (start[axis] < low || start[axis] > high)
						return std::nullopt;
					continue;
				}
				double t0 = (low - start[axis]) / delta[axis];
				double t1 = (high - start[axis]) / delta[axis];
				if (t0 > t1)
					std::swap(t0, t1);
				enter = std::max(enter, t0);
				leave = std::min(leave, t1);
				if (enter > leave)
					return std::nullopt;
			}
			return enter;
		}

		partition::Bounds Joined(const partition::Bounds& a, const partition::Bounds& b)
		{
			partition::Bounds out = a;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				out.min[axis] = std::min(out.min[axis], b.min[axis]);
				out.max[axis] = std::max(out.max[axis], b.max[axis]);
			}
			return out;
		}
	}

	MeshTraceTree::MeshTraceTree(std::shared_ptr<const TriangleMesh> mesh) : mesh_(std::move(mesh))
	{
		const auto& triangles = mesh_->triangles;
		if (triangles.empty())
			return;
		std::vector<partition::Bounds> boxes(triangles.size());
		std::vector<math::Vector3d> centres(triangles.size());
		for (std::size_t t = 0; t < triangles.size(); ++t)
		{
			const auto& corners = triangles[t].vertices;
			const auto& first = mesh_->vertices[corners[0]].position;
			boxes[t] = {first, first};
			for (auto corner : corners)
				boxes[t] = Joined(boxes[t], {mesh_->vertices[corner].position, mesh_->vertices[corner].position});
			centres[t] = (boxes[t].min + boxes[t].max) * 0.5;
		}
		order_.resize(triangles.size());
		std::iota(order_.begin(), order_.end(), 0u);
		nodes_.reserve(triangles.size() / 2 + 1);
		Build(0, static_cast<std::uint32_t>(order_.size()), boxes, centres);
	}

	std::uint32_t MeshTraceTree::Build(std::uint32_t begin, std::uint32_t end, std::vector<partition::Bounds>& boxes,
		std::vector<math::Vector3d>& centres)
	{
		auto index = static_cast<std::uint32_t>(nodes_.size());
		nodes_.emplace_back();
		partition::Bounds bounds = boxes[order_[begin]];
		partition::Bounds middles{centres[order_[begin]], centres[order_[begin]]};
		for (auto i = begin; i < end; ++i)
		{
			bounds = Joined(bounds, boxes[order_[i]]);
			middles = Joined(middles, {centres[order_[i]], centres[order_[i]]});
		}
		nodes_[index].bounds = bounds;
		if (end - begin <= LeafTriangles)
		{
			nodes_[index].first = begin;
			nodes_[index].count = end - begin;
			return index;
		}
		std::size_t axis = 0;
		auto size = middles.max - middles.min;
		if (size.y > size[axis])
			axis = 1;
		if (size.z > size[axis])
			axis = 2;
		auto half = begin + (end - begin) / 2;
		std::nth_element(order_.begin() + begin, order_.begin() + half, order_.begin() + end,
			[&](std::uint32_t a, std::uint32_t b) { return centres[a][axis] < centres[b][axis]; });
		Build(begin, half, boxes, centres);
		auto second = Build(half, end, boxes, centres);
		nodes_[index].first = second;
		return index;
	}

	std::optional<MeshHit> MeshTraceTree::Sweep(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const
	{
		if (nodes_.empty())
			return std::nullopt;
		// nearest first, nothing past the best hit so far: a hit stops short of where the box enters a node, by up to
		// the epsilon, so a node is looked in up to a little past the best
		std::optional<MeshHit> best;
		auto limit = [&] {
			double closing = std::max(math::Length(delta), 1e-9);
			return best ? std::min(1.0, best->fraction + 2.0 * TraceEpsilon / closing) : 1.0;
		};
		auto root = Entering(nodes_[0].bounds, start, delta, extents, 1.0);
		if (!root)
			return std::nullopt;
		std::vector<std::pair<std::uint32_t, double>> pending{{0u, *root}};
		while (!pending.empty())
		{
			auto [at, entered] = pending.back();
			pending.pop_back();
			if (entered > limit())
				continue;
			const auto& node = nodes_[at];
			if (node.count == 0)
			{
				auto first = Entering(nodes_[at + 1].bounds, start, delta, extents, limit());
				auto second = Entering(nodes_[node.first].bounds, start, delta, extents, limit());
				// the nearer last, so it's looked in first
				if (first && second && *first < *second)
				{
					pending.emplace_back(node.first, *second);
					pending.emplace_back(at + 1, *first);
				}
				else
				{
					if (first)
						pending.emplace_back(at + 1, *first);
					if (second)
						pending.emplace_back(node.first, *second);
				}
				continue;
			}
			for (auto i = node.first; i < node.first + node.count; ++i)
			{
				const auto& triangle = mesh_->triangles[order_[i]];
				std::array<math::Vector3d, 3> corners{mesh_->vertices[triangle.vertices[0]].position,
					mesh_->vertices[triangle.vertices[1]].position, mesh_->vertices[triangle.vertices[2]].position};
				auto hit = SweepTriangle(corners, start, delta, extents);
				if (!hit)
					continue;
				if (!best || hit->fraction < best->fraction || (hit->startSolid && !best->startSolid))
				{
					hit->triangle = order_[i];
					best = hit;
				}
			}
		}
		return best;
	}

	std::size_t MeshTraceTree::Bytes() const
	{
		auto& mesh = *mesh_;
		return nodes_.size() * sizeof(Node) + order_.size() * sizeof(std::uint32_t) + mesh.vertices.size() * sizeof(MeshVertex) +
			mesh.triangles.size() * sizeof(MeshTriangle);
	}
}
