#include "gmx/server/entities.h"

#include <cmath>
#include <cstring>

namespace gmx::server
{
	namespace
	{
		/// vphysics goes through float metres and float 39.37, a couple of float steps all told
		constexpr double FloatSteps = 4.0;

		constexpr std::uint8_t MoveTypeVPhysics = 6;
		constexpr std::int32_t DirtyAbsTransform = 1 << 11;

		bool SameWithinFloat(float game, double value)
		{
			if (!std::isfinite(game) || !std::isfinite(value))
				return false;
			double step = std::nextafter(std::abs(game), INFINITY) - std::abs(game);
			return std::abs(static_cast<double>(game) - value) <= FloatSteps * step;
		}
	}

	bool SameWithinFloat(const math::Vector3f& game, const math::Vector3d& value)
	{
		return SameWithinFloat(game.x, value.x) && SameWithinFloat(game.y, value.y) && SameWithinFloat(game.z, value.z);
	}

	void Entities::Added(std::byte* entity, std::uint32_t handle)
	{
		origins_.Track(AbsOrigin(entity), AbsOriginField, entity);
		byHandle_[handle] = entity;
	}

	void Entities::Removed(std::byte* entity, std::uint32_t handle)
	{
		origins_.ForgetOwner(entity);
		byHandle_.erase(handle);
	}

	std::byte* Entities::FromHandle(std::uint32_t handle) const
	{
		auto found = byHandle_.find(handle);
		return found == byHandle_.end() ? nullptr : found->second;
	}

	math::Vector3f* Entities::AbsOrigin(std::byte* entity) const
	{
		return reinterpret_cast<math::Vector3f*>(entity + binary_.absOriginOffset);
	}

	void* Entities::PhysicsObject(std::byte* entity) const
	{
		void* object;
		std::memcpy(&object, entity + binary_.physicsObjectOffset, sizeof(object));
		return object;
	}

	bool Entities::MovedByPhysics(std::byte* entity) const
	{
		return static_cast<std::uint8_t>(entity[binary_.moveTypeOffset]) == MoveTypeVPhysics;
	}

	bool Entities::AbsTransformDirty(std::byte* entity) const
	{
		std::int32_t flags;
		std::memcpy(&flags, entity + binary_.engineFlagsOffset, sizeof(flags));
		return (flags & DirtyAbsTransform) != 0;
	}

	math::Vector3d Entities::Origin(std::byte* entity)
	{
		return origins_.Read(AbsOrigin(entity));
	}

	void Entities::AcceptOrigin(std::byte* entity, const math::Vector3d& origin)
	{
		origins_.Accept(AbsOrigin(entity), origin);
	}
}
