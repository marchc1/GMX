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
#include <unordered_set>
#include <utility>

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

	/// An entity's surrounding bounds in double, and the floats the game was given for them
	struct SurroundingBounds
	{
		math::Vector3f mins;
		math::Vector3f maxs;
		math::Vector3d doubleMins;
		math::Vector3d doubleMaxs;
	};

	class Entities
	{
	public:
		explicit Entities(const ServerBinary& binary) : binary_(binary) {}

		const ServerBinary& Binary() const { return binary_; }

		void Added(std::byte* entity, std::uint32_t handle);
		void Removed(std::byte* entity, std::uint32_t handle);

		/// Null for handles that aren't a live entity
		std::byte* FromHandle(std::uint32_t handle) const;
		/// By entity index (the handle's low bits), as the engine numbers edicts
		std::byte* FromIndex(int index) const;

		/// NOTE: visit can't add or remove entities
		template <class Visit>
		void ForEach(Visit&& visit) const
		{
			for (const auto& [handle, entity] : byHandle_)
				visit(entity);
		}

		math::Vector3f* AbsOrigin(std::byte* entity) const;
		/// IPhysicsObject*, null without one
		void* PhysicsObject(std::byte* entity) const;

		/// MOVETYPE_VPHYSICS: physics drives the entity, not the other way round
		bool MovedByPhysics(std::byte* entity) const;
		/// EFL_DIRTY_ABSTRANSFORM: m_vecAbsOrigin is stale until GetAbsOrigin recomputes it
		bool AbsTransformDirty(std::byte* entity) const;
		std::int32_t EngineFlags(std::byte* entity) const;
		void SetAbsTransformDirty(std::byte* entity);
		bool HasParent(std::byte* entity) const;
		/// m_rgflCoordinateFrame, the game's float matrix3x4_t
		float* CoordinateFrame(std::byte* entity) const;

		/// The double, or the float if something else wrote it since
		math::Vector3d Origin(std::byte* entity);
		/// The game wrote this origin as its float
		void AcceptOrigin(std::byte* entity, const math::Vector3d& origin);
		/// The game is about to write this origin as its float
		void ExpectOrigin(std::byte* entity, const math::Vector3d& origin);
		/// ...or as this float, rounded its own way
		void ExpectOrigin(std::byte* entity, const math::Vector3f& written, const math::Vector3d& origin);

		/// EntityToWorldTransform: the game's rotation with the double origin. As current as the game's matrix
		math::Matrix3x4d ToWorld(std::byte* entity);

		mirror::ShadowTable& Origins() { return origins_; }

		KeyValues& KeyValuesFor(std::byte* entity) { return keyValues_[entity]; }
		const KeyValues* KeyValuesOf(std::byte* entity) const;

		/// A float position the game keeps for an entity besides its origin, like a player's physics target
		void SetStandIn(std::byte* entity, const math::Vector3f& floats, const math::Vector3d& value) { standIns_[entity] = {floats, value}; }
		/// Its double, the first time the game passes that float on
		std::optional<math::Vector3d> TakeStandIn(std::byte* entity, const math::Vector3f& floats);

		void SetSurroundingBounds(std::byte* entity, const SurroundingBounds& bounds) { surrounding_[entity] = bounds; }
		void ForgetSurroundingBounds(std::byte* entity) { surrounding_.erase(entity); }
		const SurroundingBounds* SurroundingBoundsOf(std::byte* entity) const;

		/// A player, seen moving
		void NotePlayer(std::byte* entity) { players_.insert(entity); }
		const std::unordered_set<std::byte*>& Players() const { return players_; }

	private:
		ServerBinary binary_;
		mirror::ShadowTable origins_;
		std::unordered_map<std::uint32_t, std::byte*> byHandle_;
		std::unordered_map<int, std::byte*> byIndex_;
		std::unordered_map<std::byte*, KeyValues> keyValues_;
		std::unordered_map<std::byte*, SurroundingBounds> surrounding_;
		std::unordered_map<std::byte*, std::pair<math::Vector3f, math::Vector3d>> standIns_;
		std::unordered_set<std::byte*> players_;
	};

	/// Null until server.dll has loaded
	Entities* TrackedEntities();

	/// Whether a float the game computed is that double, give or take its own rounding
	bool SameWithinFloat(const math::Vector3f& game, const math::Vector3d& value);
}
