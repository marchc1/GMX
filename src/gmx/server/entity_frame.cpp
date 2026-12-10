#include "gmx/server/entity_frame.h"

#include "gmx/engine/partition_patch.h"
#include "gmx/lua/lua_calls_patch.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/collision_property_patch.h"
#include "gmx/server/entities.h"
#include "gmx/server/frame_arguments.h"
#include "gmx/server/lua_stored_vectors.h"
#include "gmx/vphysics/creation_patch.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/position_patch.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <algorithm>
#include <cmath>

namespace gmx::server
{
	namespace
	{
		thread_local EntityFrame* active = nullptr;
		/// Frames Lua calls suspended, innermost last (null where there was nothing to suspend)
		struct Suspension
		{
			EntityFrame* frame;
			ConvertedArguments arguments;
		};
		thread_local std::vector<Suspension> suspendedForLua;

		// m_rgflCoordinateFrame's translation
		constexpr std::array<std::size_t, 3> Translation = {3, 7, 11};

		math::Vector3f& FloatsAt(std::byte* entity, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<math::Vector3f*>(entity + offset);
		}

		template <class Vector>
		double Largest(const Vector& v)
		{
			return std::max({std::abs(double(v.x)), std::abs(double(v.y)), std::abs(double(v.z))});
		}

		void PutTranslation(float* frame, const math::Vector3f& origin)
		{
			frame[Translation[0]] = origin.x;
			frame[Translation[1]] = origin.y;
			frame[Translation[2]] = origin.z;
		}

		void OnLuaCall(bool entering, lua::lua_State* L, int arguments, int, int)
		{
			if (entering)
			{
				ContactPointsToDouble(L, arguments);
				auto* frame = (active && !active->Suspended()) ? active : nullptr;
				Suspension suspension{frame, {}};
				if (frame)
				{
					frame->Suspend();
					suspension.arguments = ArgumentsToWorld(L, arguments, *frame);
				}
				suspendedForLua.push_back(std::move(suspension));
				return;
			}
			if (suspendedForLua.empty())
				return;
			auto suspension = std::move(suspendedForLua.back());
			suspendedForLua.pop_back();
			if (suspension.frame)
			{
				ArgumentsToFrame(L, suspension.arguments, *suspension.frame);
				suspension.frame->Resume();
			}
		}
	}

	EntityFrame* EntityFrame::Active()
	{
		return active;
	}

	EntityFrame::EntityFrame(Entities& entities, const math::Vector3d& origin) : entities_(entities), origin_(origin), outer_(active)
	{
		active = this;
		queries_.emplace(origin);
	}

	EntityFrame::~EntityFrame()
	{
		queries_.reset();
		ObjectsToWorld();
		for (auto& entry : placed_)
			Restore(entry);
		for (auto* entity : created_)
			ToWorld(entity);
		active = outer_;
	}

	bool EntityFrame::Place(std::byte* entity)
	{
		if (!entity)
			return false;
		if (Placed(entity))
			return true;
		Entry entry{.entity = entity};
		if (!PlaceEntry(entry))
			return false;
		placed_.push_back(entry);
		return true;
	}

	bool EntityFrame::PlaceEntry(Entry& entry)
	{
		auto* entity = entry.entity;
		auto* abs = entities_.AbsOrigin(entity);
		if (!entities_.Origins().Tracks(abs))
			return false;

		auto localOffset = entities_.Binary().localOriginOffset;
		auto* frame = entities_.CoordinateFrame(entity);
		entry.value = entities_.Origin(entity);
		entry.savedAbs = *abs;
		entry.savedLocal = FloatsAt(entity, localOffset);
		for (std::size_t i = 0; i < 3; ++i)
			entry.savedTranslation[i] = frame[Translation[i]];
		// with no parent its local origin is its origin
		entry.localIsAbs = !entities_.HasParent(entity) && mirror::SameBits(entry.savedLocal, entry.savedAbs);
		// a stale transform is worked out again from the local origin, so only that has to be placed
		entry.dirty = entities_.AbsTransformDirty(entity);
		if (entry.dirty && !entry.localIsAbs)
			return false;
		entry.placedAbs = Relative(entry.value);

		*abs = entry.placedAbs;
		if (entry.localIsAbs)
			FloatsAt(entity, localOffset) = entry.placedAbs;
		PutTranslation(frame, entry.placedAbs);
		// whatever reads its double meanwhile still gets it
		entities_.AcceptOrigin(entity, entry.value);
		entry.bones = PoseBonesAgain(entity);
		entry.stored = StoredPositions::ToFrame(entity, origin_);
		entry.active = true;
		return true;
	}

	void EntityFrame::Restore(Entry& entry)
	{
		if (!entry.active)
			return;
		entry.active = false;
		auto localOffset = entities_.Binary().localOriginOffset;
		auto& abs = *entities_.AbsOrigin(entry.entity);
		auto& local = FloatsAt(entry.entity, localOffset);
		auto* frame = entities_.CoordinateFrame(entry.entity);
		bool absMoved = !mirror::SameBits(abs, entry.placedAbs);
		// SetLocalOrigin leaves the abs origin stale
		bool unparented = entry.localIsAbs && !entities_.HasParent(entry.entity);
		bool localMoved = unparented && !mirror::SameBits(local, entry.placedAbs);
		if (!absMoved && !localMoved)
		{
			abs = entry.savedAbs;
			local = entry.savedLocal;
			for (std::size_t i = 0; i < 3; ++i)
				frame[Translation[i]] = entry.savedTranslation[i];
			// worked out from the placed one meanwhile: again from the real one
			if (entry.dirty)
				entities_.SetAbsTransformDirty(entry.entity);
		}
		else
		{
			// the call moved it
			bool stale = entities_.AbsTransformDirty(entry.entity);
			entry.value = Absolute((localMoved && (stale || !absMoved)) ? local : abs);
			abs = mirror::Narrow(entry.value);
			if (unparented)
				local = abs;
			PutTranslation(frame, abs);
		}
		StoredPositions::ToWorld(entry.entity, entry.stored, origin_);
		entry.stored.clear();
		entities_.AcceptOrigin(entry.entity, entry.value);
		// and where it really is for everyone else
		if (entry.bones)
			PoseBonesAgain(entry.entity);
	}

	void EntityFrame::ToWorld(std::byte* entity)
	{
		auto* abs = entities_.AbsOrigin(entity);
		if (!entities_.Origins().Tracks(abs))
			return;
		auto localOffset = entities_.Binary().localOriginOffset;
		auto& local = FloatsAt(entity, localOffset);
		bool parented = entities_.HasParent(entity);
		// a stale transform: its abs origin isn't worked out yet, the local one is where it is
		bool stale = !parented && entities_.AbsTransformDirty(entity);
		const auto& relative = stale ? local : *abs;
		// made from something the frame didn't place
		if (Largest(relative) > Largest(origin_) * 0.5)
			return;
		bool localIsAbs = stale || (!parented && mirror::SameBits(local, *abs));
		auto value = Absolute(relative);
		*abs = mirror::Narrow(value);
		if (localIsAbs)
			local = *abs;
		PutTranslation(entities_.CoordinateFrame(entity), *abs);
		entities_.AcceptOrigin(entity, value);
		StoredPositions::CreatedToWorld(entity, origin_);
		PoseBonesAgain(entity);
	}

	void EntityFrame::Created(std::byte* entity)
	{
		if (!suspended_)
			created_.push_back(entity);
	}

	void EntityFrame::Removed(std::byte* entity)
	{
		std::erase(created_, entity);
		std::erase_if(placed_, [&](const Entry& entry) { return entry.entity == entity; });
		if (outer_)
			outer_->Removed(entity);
	}

	void EntityFrame::Suspend()
	{
		if (suspended_)
			return;
		// the call into Lua sets the query frame aside itself
		ObjectsToWorld();
		for (auto& entry : placed_)
			Restore(entry);
		// made so far: in world space for Lua, and placed with the rest after
		for (auto* entity : created_)
		{
			ToWorld(entity);
			placed_.push_back(Entry{.entity = entity});
		}
		created_.clear();
		suspended_ = true;
	}

	void EntityFrame::Resume()
	{
		if (!suspended_)
			return;
		suspended_ = false;
		for (auto& entry : placed_)
			PlaceEntry(entry);
	}

	void EntityFrame::CreatedObject(void* object)
	{
		objects_.push_back(object);
	}

	void EntityFrame::DestroyedObject(void* object)
	{
		std::erase(objects_, object);
		if (outer_)
			outer_->DestroyedObject(object);
	}

	bool EntityFrame::MadeObject(const void* object) const
	{
		return std::ranges::find(objects_, object) != objects_.end();
	}

	void EntityFrame::ObjectsToWorld()
	{
		auto objects = vphysics::DoublePhysicsObjects();
		for (auto* object : objects_)
		{
			auto* game = static_cast<vphysics::GamePhysicsObject*>(object);
			auto pose = objects->GetPosition(game);
			objects->SetPosition(game, origin_ + pose.position, pose.angles, true);
		}
		objects_.clear();
	}

	bool EntityFrame::Placed(const std::byte* entity) const
	{
		return std::ranges::any_of(placed_, [&](const Entry& entry) { return entry.entity == entity && entry.active; });
	}

	math::Vector3f EntityFrame::Relative(const math::Vector3d& position) const
	{
		return mirror::Narrow(position - origin_);
	}

	math::Vector3d EntityFrame::Absolute(const math::Vector3f& relative) const
	{
		return origin_ + math::Vector3d(relative);
	}

	void ConnectEntityFrames()
	{
		lua::SetServerCallObserver(&OnLuaCall);
		vphysics::SetObjectDestroyedHandler([](vphysics::GamePhysicsObject* object) {
			if (active)
				active->DestroyedObject(object);
		});
		// what a search in the frame finds is read relative to it
		engine::SetFoundInFrame([](void* entity) {
			if (active && !active->Suspended())
				active->Place(static_cast<std::byte*>(entity));
		});
		vphysics::SetFrameRelative([](const void* object) { return active && !active->Suspended() && active->MadeObject(object); });
	}
}
