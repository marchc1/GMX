#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/math/vector.h"

#include <expected>
#include <optional>
#include <string>

// Vectors the game stores as floats for Lua to read back: networked vars, DTVars, damage and effect positions.
// A far one is kept in double beside the store, and handed back while what the store holds is still it rounded

namespace gmx::server
{
	/// A CTakeDamageInfo's damage (or reported) position, kept in double the way SetDamagePosition keeps it
	void KeepDamagePosition(const void* info, bool reported, const math::Vector3d& position);
	/// The double behind it, while its float is still that
	std::optional<math::Vector3d> DamagePosition(const void* info, bool reported);

	/// A collision table's HitPos (PhysicsCollide) in double, among the arguments of a Lua call about to start
	void ContactPointsToDouble(lua::lua_State* L, int arguments);

	std::expected<void, std::string> InstallStoredVectors(const lua::Api& api, lua::lua_State* L);
}
