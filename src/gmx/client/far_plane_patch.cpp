#include "gmx/client/far_plane_patch.h"

#include "gmx/client/client_binary.h"
#include "gmx/client/far_plane_sites.h"
#include "gmx/client/level_renderer.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/partition/spatial_grid.h"
#include "gmx/platform/rtti.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>

namespace gmx::client
{
	namespace
	{
		/// What the stock default works out to, in the same float maths: r_mapextents' 16,384 x sqrt(3)
		constexpr float StockFar = 16384.0f * 1.73205080757f;
		constexpr float WorldFar = 1048576.0f;
		/// The near plane is this share of the way to the nearest thing, at most
		constexpr double NearShare = 1.0 / 8.0;
		/// How far up an entity's parents are followed
		constexpr int ParentDepth = 8;

		using GetZFn = float (*)(void* self);
		using GetLocalPlayerFn = void* (*)();
		using GetEntityFn = void* (*)(void* list, int index);
		using GetEntityFromHandleFn = void* (*)(void* list, const std::uint32_t* handle);
		using RenderBoundsFn = void (*)(void* renderable, math::Vector3f* mins, math::Vector3f* maxs);

		struct State
		{
			std::optional<Detour> nearDetour;
			std::optional<Detour> farDetour;
			GetZFn originalNear = nullptr;
			GetZFn originalFar = nullptr;
			ClientBinary binary;
			ModuleImage image;
			int renderBoundsWorldspaceSlot = 0;
			void* entityList = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*static_cast<Fn* const*>(object))[slot];
		}

		/// The local player's, its viewmodel's, or on one of those: weapons in hand, hands, beams
		bool Carried(const State& state, void* entity, void* player)
		{
			for (int depth = 0; entity && depth < ParentDepth; ++depth)
			{
				if (entity == player || platform::DerivesFrom(entity, "C_BaseViewModel"))
					return true;
				std::uint32_t parent = InvalidHandle;
				std::memcpy(&parent, static_cast<const std::byte*>(entity) + state.binary.moveParent, sizeof(parent));
				if (parent == InvalidHandle)
					return false;
				entity = Virtual<GetEntityFromHandleFn>(state.entityList, GetClientEntityFromHandleSlot)(state.entityList, &parent);
			}
			return false;
		}

		/// From the eye, in the frame, to the nearest entity's render bounds, up to reach. Not what a first person view
		/// doesn't see: the player's own body around the eye, and what it carries
		double NearestEntity(State& state, const math::Vector3f& eye, double reach)
		{
			if (!state.entityList)
			{
				auto list = EntityList(state.image);
				if (!list)
					return 0.0;
				state.entityList = *list;
			}
			auto* player = reinterpret_cast<GetLocalPlayerFn>(state.binary.getLocalPlayer)();
			auto getEntity = Virtual<GetEntityFn>(state.entityList, GetClientEntitySlot);
			math::Vector3d at(eye);
			double nearest = reach;
			for (int index = 0; index < EntityEntries; ++index)
			{
				auto* entity = getEntity(state.entityList, index);
				if (!entity || !platform::DerivesFrom(entity, "C_BaseEntity"))
					continue;
				if (entity != player && Carried(state, entity, player))
					continue;
				auto* renderable = static_cast<std::byte*>(entity) + state.binary.renderable;
				math::Vector3f mins, maxs;
				Virtual<RenderBoundsFn>(renderable, state.renderBoundsWorldspaceSlot)(renderable, &mins, &maxs);
				partition::Bounds bounds{math::Vector3d(mins), math::Vector3d(maxs)};
				if (entity == player && partition::Contains(bounds, at))
					continue;
				nearest = std::min(nearest, partition::DistanceTo(bounds, at));
			}
			return nearest;
		}

		float GetZNearHook(void* self)
		{
			auto& state = Current();
			float near = state.originalNear(self);
			if (!level::CurrentLevel())
				return near;
			auto view = LastViewClearance();
			if (!view || view->distance * NearShare <= near)
				return near;
			double nearest = NearestEntity(state, view->eye, view->distance);
			return static_cast<float>(std::max(nearest * NearShare, static_cast<double>(near)));
		}

		float GetZFarHook(void* self)
		{
			float far = Current().originalFar(self);
			if (far != StockFar)
				return far;
			if (level::CurrentLevel())
				return WorldFar;
			return far;
		}

		std::expected<void, std::string> Hook(const ModuleImage& image, const Site& site, void* replacement, std::optional<Detour>& detour,
			GetZFn& original)
		{
			auto function = site.Resolve(image);
			if (!function)
				return std::unexpected(function.error());
			auto made = Detour::Create(reinterpret_cast<void*>(function->Address()), replacement);
			if (!made)
				return std::unexpected(made.error());
			original = made->Original<GetZFn>();
			if (auto enabled = made->Enable(); !enabled)
				return enabled;
			detour = std::move(*made);
			return {};
		}
	}

	std::expected<void, std::string> FarPlanePatch::Apply(const ModuleImage& image)
	{
		auto binary = ClientBinary::Shared(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto renderBounds = sites::RenderBoundsWorldspaceSlot.Get();
		if (!renderBounds)
			return std::unexpected(renderBounds.error());
		auto& state = Current();
		state.binary = *binary;
		state.image = image;
		state.renderBoundsWorldspaceSlot = *renderBounds;
		if (auto hooked = Hook(image, sites::GetZFar, reinterpret_cast<void*>(&GetZFarHook), state.farDetour, state.originalFar); !hooked)
			return hooked;
		return Hook(image, sites::GetZNear, reinterpret_cast<void*>(&GetZNearHook), state.nearDetour, state.originalNear);
	}
}
