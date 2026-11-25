#pragma once

#include "gmx/math/matrix.h"
#include "gmx/math/vector.h"
#include "gmx/mirror/shadow_table.h"
#include "gmx/server/server_binary.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

// Every server entity from CGlobalEntityList::OnAddEntity to OnRemoveEntity, with a double for its m_vecAbsOrigin.
// This is NOT thread safe: entities are made, moved and removed on the game thread

namespace gmx::server
{
	inline constexpr mirror::Field AbsOriginField{"m_vecAbsOrigin"};

	/// Keyvalues Lua set on an entity, in double. The game parses them into floats
	class KeyValues
	{
	public:
		void Set(std::string_view key, const math::Vector3d& value);
		void Set(std::string_view key, double value);

		std::optional<math::Vector3d> Vector(std::string_view key) const;
		std::optional<double> Number(std::string_view key) const;

	private:
		std::unordered_map<std::string, math::Vector3d> vectors_;
		std::unordered_map<std::string, double> numbers_;
	};

	class Entities
	{
	public:
		explicit Entities(const ServerBinary& binary) : binary_(binary) {}

		void Added(std::byte* entity, std::uint32_t handle);
		void Removed(std::byte* entity, std::uint32_t handle);

		/// Null for handles that aren't a live entity
		std::byte* FromHandle(std::uint32_t handle) const;

		math::Vector3f* AbsOrigin(std::byte* entity) const;
		/// IPhysicsObject*, null without one
		void* PhysicsObject(std::byte* entity) const;

		/// MOVETYPE_VPHYSICS: physics drives the entity, not the other way round
		bool MovedByPhysics(std::byte* entity) const;
		/// EFL_DIRTY_ABSTRANSFORM: m_vecAbsOrigin is stale until GetAbsOrigin recomputes it
		bool AbsTransformDirty(std::byte* entity) const;

		/// The double, or the float if something else wrote it since
		math::Vector3d Origin(std::byte* entity);
		/// The game wrote this origin as its float
		void AcceptOrigin(std::byte* entity, const math::Vector3d& origin);

		/// EntityToWorldTransform: the game's rotation with the double origin. As current as the game's matrix
		math::Matrix3x4d ToWorld(std::byte* entity);

		mirror::ShadowTable& Origins() { return origins_; }

		KeyValues& KeyValuesFor(std::byte* entity) { return keyValues_[entity]; }
		const KeyValues* KeyValuesOf(std::byte* entity) const;

	private:
		ServerBinary binary_;
		mirror::ShadowTable origins_;
		std::unordered_map<std::uint32_t, std::byte*> byHandle_;
		std::unordered_map<std::byte*, KeyValues> keyValues_;
	};

	/// Null until server.dll has loaded
	Entities* TrackedEntities();

	/// Whether a float the game computed is that double, give or take its own rounding
	bool SameWithinFloat(const math::Vector3f& game, const math::Vector3d& value);
}
