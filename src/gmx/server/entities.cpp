#include "gmx/server/entities.h"

#include "gmx/mirror/mirror.h"

#include <cmath>
#include <algorithm>
#include <cctype>
#include <cstring>

namespace gmx::server
{
	namespace
	{
		// CBaseHandle: the entity index in the low bits, a serial number above
		constexpr std::uint32_t IndexBits = 14;

		int IndexOf(std::uint32_t handle)
		{
			return static_cast<int>(handle & ((1u << IndexBits) - 1));
		}
	}

	namespace
	{
		/// vphysics goes through float metres and float 39.37, a couple of float steps all told
		constexpr double FloatSteps = 4.0;
		/// ...and through the mass centre's float offset, which is off by more than a small coordinate's steps
		constexpr double MinimumStep = 1.0 / 256.0;

		constexpr std::uint8_t MoveTypeVPhysics = 6;
		constexpr std::int32_t DirtyAbsTransform = 1 << 11;

		bool SameWithinFloat(float game, double value)
		{
			if (!std::isfinite(game) || !std::isfinite(value))
				return false;
			double step = std::max(static_cast<double>(std::nextafter(std::abs(game), INFINITY) - std::abs(game)), MinimumStep);
			return std::abs(static_cast<double>(game) - value) <= FloatSteps * step;
		}
	}

	bool SameWithinFloat(const math::Vector3f& game, const math::Vector3d& value)
	{
		return SameWithinFloat(game.x, value.x) && SameWithinFloat(game.y, value.y) && SameWithinFloat(game.z, value.z);
	}

	namespace
	{
		/// Keyvalue names are case insensitive
		std::string Lowercase(std::string_view key)
		{
			std::string lower(key);
			std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return lower;
		}
	}

	void KeyValues::Set(std::string_view key, const math::Vector3d& value)
	{
		vectors_[Lowercase(key)] = value;
	}

	void KeyValues::Set(std::string_view key, double value)
	{
		numbers_[Lowercase(key)] = value;
	}

	std::optional<math::Vector3d> KeyValues::Vector(std::string_view key) const
	{
		auto found = vectors_.find(Lowercase(key));
		return found == vectors_.end() ? std::nullopt : std::optional(found->second);
	}

	std::optional<double> KeyValues::Number(std::string_view key) const
	{
		auto found = numbers_.find(Lowercase(key));
		return found == numbers_.end() ? std::nullopt : std::optional(found->second);
	}

	const KeyValues* Entities::KeyValuesOf(std::byte* entity) const
	{
		auto found = keyValues_.find(entity);
		return found == keyValues_.end() ? nullptr : &found->second;
	}

	void Entities::Added(std::byte* entity, std::uint32_t handle)
	{
		origins_.Track(AbsOrigin(entity), AbsOriginField, entity);
		byHandle_[handle] = entity;
		byIndex_[IndexOf(handle)] = entity;
	}

	void Entities::Removed(std::byte* entity, std::uint32_t handle)
	{
		origins_.ForgetOwner(entity);
		byHandle_.erase(handle);
		if (auto found = byIndex_.find(IndexOf(handle)); found != byIndex_.end() && found->second == entity)
			byIndex_.erase(found);
		keyValues_.erase(entity);
		surrounding_.erase(entity);
		standIns_.erase(entity);
		players_.erase(entity);
	}

	std::byte* Entities::FromIndex(int index) const
	{
		auto found = byIndex_.find(index);
		return found == byIndex_.end() ? nullptr : found->second;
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
		return (EngineFlags(entity) & DirtyAbsTransform) != 0;
	}

	void Entities::SetAbsTransformDirty(std::byte* entity)
	{
		*reinterpret_cast<std::int32_t*>(entity + binary_.engineFlagsOffset) |= DirtyAbsTransform;
	}

	bool Entities::HasParent(std::byte* entity) const
	{
		constexpr std::uint32_t InvalidHandle = 0xFFFFFFFF;
		return *reinterpret_cast<const std::uint32_t*>(entity + binary_.moveParentOffset) != InvalidHandle;
	}

	std::int32_t Entities::EngineFlags(std::byte* entity) const
	{
		std::int32_t flags;
		std::memcpy(&flags, entity + binary_.engineFlagsOffset, sizeof(flags));
		return flags;
	}

	float* Entities::CoordinateFrame(std::byte* entity) const
	{
		return reinterpret_cast<float*>(entity + binary_.coordinateFrameOffset);
	}

	const SurroundingBounds* Entities::SurroundingBoundsOf(std::byte* entity) const
	{
		auto found = surrounding_.find(entity);
		return found == surrounding_.end() ? nullptr : &found->second;
	}

	math::Vector3d Entities::Origin(std::byte* entity)
	{
		return origins_.Read(AbsOrigin(entity));
	}

	math::Matrix3x4d Entities::ToWorld(std::byte* entity)
	{
		math::Matrix3x4f frame;
		std::memcpy(&frame, entity + binary_.coordinateFrameOffset, sizeof(frame));
		auto matrix = math::Matrix3x4d::FromFloat(frame);
		matrix.SetOrigin(Origin(entity));
		return matrix;
	}

	std::optional<math::Vector3d> Entities::TakeStandIn(std::byte* entity, const math::Vector3f& floats)
	{
		auto known = standIns_.find(entity);
		if (known == standIns_.end() || !mirror::SameBits(known->second.first, floats))
			return std::nullopt;
		auto value = known->second.second;
		standIns_.erase(known);
		return value;
	}

	void Entities::ExpectOrigin(std::byte* entity, const math::Vector3d& origin)
	{
		origins_.Expect(AbsOrigin(entity), mirror::Narrow(origin), origin);
	}

	void Entities::ExpectOrigin(std::byte* entity, const math::Vector3f& written, const math::Vector3d& origin)
	{
		origins_.Expect(AbsOrigin(entity), written, origin);
	}

	void Entities::AcceptOrigin(std::byte* entity, const math::Vector3d& origin)
	{
		origins_.Accept(AbsOrigin(entity), origin);
	}
}
