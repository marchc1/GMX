#pragma once

#include "gmx/engine/double_queries.h"
#include "gmx/server/stored_positions.h"
#include "gmx/math/vector.h"

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

// Game code works world positions out from entities' floats: eye positions, attachments, bounds, line of sight,
// what Spawn builds. Far out that's 1024-unit steps. For the length of a call, an entity frame puts the entities
// it's given at their position relative to a double origin, and engine queries in the same frame. What the call
// works out is then exact relative to that origin.
// - Anything that reads a placed entity's double meanwhile still gets it. If the call moves one, its new place is
//   taken relative to the frame.
// - Entities made during the frame are taken as relative to it too, and moved out to world space at the end.
// - What a placed entity stores for later (server/stored_positions.h) is relative to the frame too.
// - Lua called from inside sees the world as it is: the frame is suspended for it (lua_calls_patch).
// This is NOT thread safe: entities belong to the game thread

namespace gmx::server
{
	class Entities;

	class EntityFrame
	{
	public:
		/// The innermost frame on this thread, if one is open
		static EntityFrame* Active();

		EntityFrame(Entities& entities, const math::Vector3d& origin);
		~EntityFrame();
		EntityFrame(const EntityFrame&) = delete;
		EntityFrame& operator=(const EntityFrame&) = delete;

		const math::Vector3d& Origin() const { return origin_; }
		bool Suspended() const { return suspended_; }

		/// False if it can't be: it isn't tracked, or its transform needs working out again from a parent
		bool Place(std::byte* entity);
		bool Placed(const std::byte* entity) const;

		/// From the entity list while the frame is open. Removed tells the outer frames too
		void Created(std::byte* entity);
		void Removed(std::byte* entity);

		/// Physics objects made in the frame stay relative to it until it ends, so what's built from several agrees
		void CreatedObject(void* object);
		void DestroyedObject(void* object);
		bool MadeObject(const void* object) const;

		/// Everything back in world space for a while, and placed again after
		void Suspend();
		void Resume();

		math::Vector3f Relative(const math::Vector3d& position) const;
		math::Vector3d Absolute(const math::Vector3f& relative) const;

		/// A damage info's damage (or reported) position that was set and is the origin itself: its zero floats in the
		/// frame aren't "unset"
		bool DamageAtOrigin(bool reported) const { return damageAtOrigin_[reported]; }
		void SetDamageAtOrigin(bool reported, bool at) { damageAtOrigin_[reported] = at; }

	private:
		struct Entry
		{
			std::byte* entity = nullptr;
			math::Vector3d value;
			math::Vector3f savedAbs;
			math::Vector3f savedLocal;
			std::array<float, 3> savedTranslation{};
			std::vector<StoredPositions::Moved> stored;
			math::Vector3f placedAbs;
			bool localIsAbs = false;
			bool dirty = false;
			bool bones = false;
			bool active = false;
		};

		bool PlaceEntry(Entry& entry);
		void Restore(Entry& entry);
		/// Made in the frame: its floats are relative to it
		void ToWorld(std::byte* entity);
		void ObjectsToWorld();

		Entities& entities_;
		math::Vector3d origin_;
		std::vector<Entry> placed_;
		std::vector<std::byte*> created_;
		std::vector<void*> objects_;
		EntityFrame* outer_;
		bool suspended_ = false;
		bool damageAtOrigin_[2] = {};
		std::optional<engine::QueryFrame> queries_;
	};

	/// Hooks frames up to the entity list and to Lua calls
	void ConnectEntityFrames();
}
