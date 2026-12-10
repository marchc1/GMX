#include "gmx/server/stored_positions.h"

#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/stored_positions_sites.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>

namespace gmx::server
{
	namespace
	{
		// typedescription_t's fieldType values
		constexpr int TypeEmbedded = 10;
		constexpr int TypePositionVector = 15;
		// embedded by reference: the field is a pointer to the object
		constexpr std::uint16_t FlagPointer = 0x0040;

		// CAI_Path's waypoints aren't in its datadesc, and are walked by hand (stored_positions_sites.h)
		constexpr std::string_view PathClass = "CAI_Path";
		constexpr int MaxWaypoints = 256;

		// CAI_Enemies' CUtlMap index for no node
		constexpr std::uint8_t NoEnemy = 0xFF;

		constexpr int MaxDepth = 4;
		constexpr std::size_t MaxKept = 1 << 16;

		struct Hop
		{
			std::ptrdiff_t offset;
			bool deref;
		};

		/// Where one position is, from the entity: through embedded objects, some by pointer. Or a CAI_Path's
		/// waypoints, from the path
		struct Path
		{
			enum class Kind
			{
				Field,
				Waypoints,
				Enemies,
			};

			std::vector<Hop> hops;
			std::ptrdiff_t offset = 0;
			Kind kind = Kind::Field;
		};

		struct KeptValue
		{
			math::Vector3f floats;
			math::Vector3d value;
		};

		/// The game's layouts (stored_positions_sites.h)
		struct Layout
		{
			std::ptrdiff_t mapFields = 0;
			std::ptrdiff_t mapFieldCount = 0;
			std::ptrdiff_t mapClassName = 0;
			std::ptrdiff_t mapBase = 0;
			std::size_t fieldSize = 0;
			std::ptrdiff_t fieldType = 0;
			std::ptrdiff_t fieldOffset = 0;
			std::ptrdiff_t fieldCount = 0;
			std::ptrdiff_t fieldFlags = 0;
			std::ptrdiff_t fieldEmbeddedMap = 0;
			std::ptrdiff_t fieldBytes = 0;
			std::ptrdiff_t waypointNext = 0;
			std::ptrdiff_t enemiesNodes = 0;
			std::ptrdiff_t enemiesRoot = 0;
			std::size_t enemyNodeSize = 0;
			std::ptrdiff_t enemyNodeInfo = 0;
			std::ptrdiff_t enemyPositions[2] = {};
		};

		struct State
		{
			Layout layout;
			int dataDescSlot = -1;
			std::ptrdiff_t absOrigin = 0;
			std::ptrdiff_t enemies = 0;
			std::unordered_map<const void*, std::vector<Path>> byVTable;
			std::unordered_map<const math::Vector3f*, KeptValue> kept;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T Read(const std::byte* at)
		{
			T value;
			std::memcpy(&value, at, sizeof(value));
			return value;
		}

		void Collect(const std::byte* map, std::vector<Hop>& hops, std::vector<Path>& paths, int depth)
		{
			const auto& layout = Current().layout;
			if (map && depth > 0)
			{
				auto* name = Read<const char*>(map + layout.mapClassName);
				if (name && PathClass == name)
					paths.push_back({hops, 0, Path::Kind::Waypoints});
			}
			for (; map; map = Read<const std::byte*>(map + layout.mapBase))
			{
				auto* fields = Read<const std::byte*>(map + layout.mapFields);
				int count = Read<int>(map + layout.mapFieldCount);
				for (int i = 0; fields && i < count; ++i)
				{
					auto* field = fields + i * layout.fieldSize;
					int type = Read<int>(field + layout.fieldType);
					auto offset = static_cast<std::ptrdiff_t>(Read<int>(field + layout.fieldOffset));
					int elements = std::max<int>(1, Read<std::uint16_t>(field + layout.fieldCount));
					if (type == TypePositionVector)
					{
						for (int e = 0; e < elements; ++e)
							paths.push_back({hops, offset + e * static_cast<std::ptrdiff_t>(sizeof(math::Vector3f))});
					}
					else if (type == TypeEmbedded && depth < MaxDepth)
					{
						auto* embedded = Read<const std::byte*>(field + layout.fieldEmbeddedMap);
						if (!embedded)
							continue;
						bool pointer = (Read<std::uint16_t>(field + layout.fieldFlags) & FlagPointer) != 0;
						auto stride = pointer ? sizeof(void*) : static_cast<std::size_t>(Read<int>(field + layout.fieldBytes) / elements);
						for (int e = 0; e < elements; ++e)
						{
							hops.push_back({offset + e * static_cast<std::ptrdiff_t>(stride), pointer});
							Collect(embedded, hops, paths, depth + 1);
							hops.pop_back();
						}
					}
				}
			}
		}

		const std::vector<Path>& PathsOf(std::byte* entity)
		{
			auto& state = Current();
			auto* vtable = Read<const void* const*>(entity);
			auto found = state.byVTable.find(vtable);
			if (found != state.byVTable.end())
				return found->second;

			std::vector<Path> paths;
			if (state.dataDescSlot >= 0)
			{
				using GetMapFn = const std::byte* (*)(std::byte*);
				auto map = reinterpret_cast<GetMapFn>(const_cast<void*>(vtable[state.dataDescSlot]))(entity);
				std::vector<Hop> hops;
				Collect(map, hops, paths, 0);
				// frames place the origin themselves
				std::erase_if(paths, [&](const Path& path) { return path.hops.empty() && path.offset == state.absOrigin; });
				if (state.enemies && platform::DerivesFrom(entity, "CAI_BaseNPC"))
					paths.push_back({{{state.enemies, true}}, 0, Path::Kind::Enemies});
			}
			return state.byVTable.emplace(vtable, std::move(paths)).first->second;
		}

		std::byte* Follow(std::byte* entity, const Path& path)
		{
			auto* at = entity;
			for (const auto& hop : path.hops)
			{
				at += hop.offset;
				if (hop.deref)
				{
					at = Read<std::byte*>(at);
					if (!at)
						return nullptr;
				}
			}
			return at;
		}

		math::Vector3f* Resolve(std::byte* entity, const Path& path)
		{
			auto* at = Follow(entity, path);
			return at ? reinterpret_cast<math::Vector3f*>(at + path.offset) : nullptr;
		}

		template <class Visit>
		void ForEachWaypoint(std::byte* entity, const Path& path, Visit visit)
		{
			auto* object = Follow(entity, path);
			auto* waypoint = object ? Read<std::byte*>(object) : nullptr;
			for (int i = 0; waypoint && i < MaxWaypoints; ++i)
			{
				visit(reinterpret_cast<math::Vector3f*>(waypoint));
				waypoint = Read<std::byte*>(waypoint + Current().layout.waypointNext);
			}
		}

		/// Every remembered enemy's last known and last seen position, through the tree from its root
		template <class Visit>
		void ForEachEnemyPosition(std::byte* entity, const Path& path, Visit visit)
		{
			const auto& layout = Current().layout;
			auto* map = Follow(entity, path);
			auto* nodes = map ? Read<std::byte*>(map + layout.enemiesNodes) : nullptr;
			if (!nodes)
				return;
			std::uint8_t stack[256];
			int depth = 0;
			if (auto root = Read<std::uint8_t>(map + layout.enemiesRoot); root != NoEnemy)
				stack[depth++] = root;
			for (int visited = 0; depth > 0 && visited < 256; ++visited)
			{
				auto* node = nodes + stack[--depth] * layout.enemyNodeSize;
				for (int child = 0; child < 2; ++child)
				{
					auto next = Read<std::uint8_t>(node + child);
					if (next != NoEnemy && depth < 254)
						stack[depth++] = next;
				}
				auto* info = Read<std::byte*>(node + layout.enemyNodeInfo);
				if (!info)
					continue;
				for (auto offset : layout.enemyPositions)
					visit(reinterpret_cast<math::Vector3f*>(info + offset));
			}
		}

		/// Each stored position of the entity
		template <class Visit>
		void ForEachStored(std::byte* entity, Visit visit)
		{
			for (const auto& path : PathsOf(entity))
			{
				switch (path.kind)
				{
				case Path::Kind::Waypoints:
					ForEachWaypoint(entity, path, visit);
					break;
				case Path::Kind::Enemies:
					ForEachEnemyPosition(entity, path, visit);
					break;
				default:
					if (auto* floats = Resolve(entity, path))
						visit(floats);
				}
			}
		}

		bool Unset(const math::Vector3f& v)
		{
			return v.x == 0.0f && v.y == 0.0f && v.z == 0.0f;
		}

		template <class Vector>
		double Largest(const Vector& v)
		{
			return std::max({std::abs(double(v.x)), std::abs(double(v.y)), std::abs(double(v.z))});
		}

		/// Small next to the frame's origin: relative to it. A world position isn't
		bool Relative(const math::Vector3f& v, const math::Vector3d& origin)
		{
			return Largest(v) <= Largest(origin) * 0.5;
		}

		void Keep(math::Vector3f* floats, const math::Vector3d& value)
		{
			auto& kept = Current().kept;
			if (kept.size() >= MaxKept)
				kept.clear();
			*floats = mirror::Narrow(value);
			kept[floats] = {*floats, value};
		}

		StoredPositions::Moved Place(math::Vector3f* floats, const math::Vector3d& origin)
		{
			StoredPositions::Moved entry{floats, *floats, *floats};
			if (!Unset(*floats) && !Relative(*floats, origin))
			{
				auto value = StoredPositions::Kept(floats).value_or(math::Vector3d(*floats));
				entry.placed = mirror::Narrow(value - origin);
				*floats = entry.placed;
			}
			return entry;
		}

		/// Unchanged: as it was. Changed by the call, but not cleared: from the frame to world
		void Unplace(math::Vector3f* floats, const StoredPositions::Moved* entry, const math::Vector3d& origin)
		{
			if (entry && mirror::SameBits(*floats, entry->placed))
			{
				*floats = entry->saved;
				return;
			}
			if (Unset(*floats) || !Relative(*floats, origin))
				return;
			Keep(floats, origin + math::Vector3d(*floats));
		}
	}

	std::expected<void, std::string> StoredPositions::Configure(int dataDescSlot, std::ptrdiff_t absOriginOffset,
		std::ptrdiff_t enemiesOffset)
	{
		Layout layout;
		std::string missing;
		auto take = [&](const auto& value, auto& into) {
			auto got = value.Get();
			if (got)
				into = *got;
			else if (missing.empty())
				missing = got.error();
		};
		take(sites::MapFields, layout.mapFields);
		take(sites::MapFieldCount, layout.mapFieldCount);
		take(sites::MapClassName, layout.mapClassName);
		take(sites::MapBase, layout.mapBase);
		take(sites::FieldSize, layout.fieldSize);
		take(sites::FieldType, layout.fieldType);
		take(sites::FieldOffset, layout.fieldOffset);
		take(sites::FieldCount, layout.fieldCount);
		take(sites::FieldFlags, layout.fieldFlags);
		take(sites::FieldEmbeddedMap, layout.fieldEmbeddedMap);
		take(sites::FieldBytes, layout.fieldBytes);
		take(sites::WaypointNext, layout.waypointNext);
		take(sites::EnemiesNodes, layout.enemiesNodes);
		take(sites::EnemiesRoot, layout.enemiesRoot);
		take(sites::EnemyNodeSize, layout.enemyNodeSize);
		take(sites::EnemyNodeInfo, layout.enemyNodeInfo);
		take(sites::EnemyLastKnown, layout.enemyPositions[0]);
		take(sites::EnemyLastSeen, layout.enemyPositions[1]);
		if (!missing.empty())
			return std::unexpected(missing);

		auto& state = Current();
		state.layout = layout;
		state.dataDescSlot = dataDescSlot;
		state.absOrigin = absOriginOffset;
		state.enemies = enemiesOffset;
		return {};
	}

	void StoredPositions::KeepMatching(std::byte* entity, const math::Vector3d& value)
	{
		auto floats = mirror::Narrow(value);
		ForEachStored(entity, [&](math::Vector3f* stored) {
			if (mirror::SameBits(*stored, floats))
				Keep(stored, value);
		});
	}

	std::optional<math::Vector3d> StoredPositions::MatchingKept(std::byte* entity, const math::Vector3f& floats)
	{
		std::optional<math::Vector3d> found;
		ForEachStored(entity, [&](math::Vector3f* stored) {
			if (!found && mirror::SameBits(*stored, floats))
				found = Kept(stored);
		});
		return found;
	}

	std::optional<math::Vector3d> StoredPositions::Kept(const math::Vector3f* floats)
	{
		const auto& kept = Current().kept;
		auto found = kept.find(floats);
		if (found == kept.end() || !mirror::SameBits(found->second.floats, *floats))
			return std::nullopt;
		return found->second.value;
	}

	std::vector<StoredPositions::Moved> StoredPositions::ToFrame(std::byte* entity, const math::Vector3d& origin)
	{
		std::vector<Moved> moved;
		ForEachStored(entity, [&](math::Vector3f* floats) { moved.push_back(Place(floats, origin)); });
		return moved;
	}

	void StoredPositions::ToWorld(std::byte* entity, const std::vector<Moved>& moved, const math::Vector3d& origin)
	{
		// what's there now: objects and waypoints can come and go during the call
		auto find = [&](const math::Vector3f* floats) -> const Moved* {
			auto found = std::ranges::find(moved, floats, &Moved::floats);
			return found != moved.end() ? &*found : nullptr;
		};
		ForEachStored(entity, [&](math::Vector3f* floats) { Unplace(floats, find(floats), origin); });
	}

	void StoredPositions::CreatedToWorld(std::byte* entity, const math::Vector3d& origin)
	{
		ToWorld(entity, {}, origin);
	}
}
