#include "gmx/lua/anchored_functions.h"

#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/lua_wrapping.h"

#include <cmath>
#include <optional>

namespace gmx::lua
{
	namespace
	{
		namespace wrapping = server::wrapping;

		/// Past this a float is coarser than stock's at the edge of its map
		constexpr double Far = 16384.0;
		constexpr int MaxArguments = 16;

		constexpr std::uint32_t Arg(int n)
		{
			return 1u << n;
		}

		constexpr std::uint32_t Args(std::initializer_list<int> list)
		{
			std::uint32_t bits = 0;
			for (int n : list)
				bits |= Arg(n);
			return bits;
		}

		// the server's util ones run in entity frames (server/lua_frame_functions.h)
		constexpr AnchoredFunction Shared[] = {
			{.name = "LerpVector", .points = Args({2, 3}), .results = Arg(1)},
		};

		constexpr AnchoredFunction Client[] = {
			{.library = "util", .name = "DistanceToLine", .points = Args({1, 2, 3}), .results = Arg(2)},
			{.library = "util", .name = "IntersectRayWithOBB", .points = Args({1, 3}), .results = Arg(1)},
			{.library = "util", .name = "IntersectRayWithPlane", .points = Args({1, 3}), .results = Arg(1)},
			{.library = "util", .name = "IntersectRayWithSphere", .points = Args({1, 3})},
			{.library = "util", .name = "IntersectRayWithTriangle", .points = Args({1, 3, 4, 5}), .results = Arg(1)},
			{.library = "util", .name = "IsBoxIntersectingBox", .points = Args({1, 2, 3, 4})},
			{.library = "util", .name = "IsBoxIntersectingSphere", .points = Args({1, 2, 3})},
			{.library = "util", .name = "IsOBBIntersectingOBB", .points = Args({1, 5})},
			{.library = "util", .name = "IsPointInCone", .points = Args({1, 2})},
			{.library = "util", .name = "IsRayIntersectingRay", .points = Args({1, 2, 3, 4})},
			{.library = "util", .name = "IsSphereIntersectingCone", .points = Args({1, 3})},
			{.library = "util", .name = "IsSphereIntersectingSphere", .points = Args({1, 3})},
			// LocalToWorld(localPos, localAng, originPos, originAngle), WorldToLocal(position, angle, newSystemOrigin,
			// newSystemAngles): what WorldToLocal gives back is local
			{.name = "LocalToWorld", .points = Arg(3), .results = Arg(1)},
			{.name = "WorldToLocal", .points = Args({1, 3})},
		};

		bool Lossy(const math::Vector3d& p)
		{
			bool far = std::abs(p.x) > Far || std::abs(p.y) > Far || std::abs(p.z) > Far;
			return far || math::Vector3d(mirror::Narrow(p)) != p;
		}

		int Wrapper(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			const auto& spec = *static_cast<const AnchoredFunction*>(api.touserdata(L, wrapping::Data));
			int arguments = api.gettop(L);
			std::optional<math::Vector3d> anchor;
			bool lossy = false;
			for (int i = 1; i <= arguments && i <= MaxArguments; ++i)
			{
				if (!(spec.points & Arg(i)))
					continue;
				if (auto point = wrapping::VectorArgument(L, i))
				{
					anchor = anchor.value_or(*point);
					lossy = lossy || Lossy(*point);
				}
			}
			if (!anchor || !lossy)
				return wrapping::CallOriginal(L);
			for (int i = 1; i <= arguments && i <= MaxArguments; ++i)
			{
				if (!(spec.points & Arg(i)))
					continue;
				if (auto point = wrapping::VectorArgument(L, i))
					wrapping::ReplaceVector(L, i, *point - *anchor);
			}
			int results = wrapping::CallOriginal(L);
			for (int i = 1; i <= results && i <= MaxArguments; ++i)
			{
				if (!(spec.results & Arg(i)))
					continue;
				if (auto point = VectorRef::At(api, L, i))
					point->Set(point->Get() + *anchor);
			}
			return results;
		}
	}

	std::span<const AnchoredFunction> SharedAnchoredFunctions()
	{
		return Shared;
	}

	std::span<const AnchoredFunction> ClientAnchoredFunctions()
	{
		return Client;
	}

	std::expected<void, std::string> InstallAnchoredFunctions(const Api& api, lua_State* L, std::span<const AnchoredFunction> functions)
	{
		std::string missing;
		for (const auto& function : functions)
		{
			auto wrapped = function.library ? wrapping::WrapLibraryWith(api, L, function.library, function.name, &Wrapper, &function)
											: wrapping::WrapGlobalWith(api, L, function.name, &Wrapper, &function);
			if (!wrapped)
				missing += (missing.empty() ? "" : ", ") + wrapped.error();
		}
		if (!missing.empty())
			return std::unexpected(missing);
		return {};
	}
}
