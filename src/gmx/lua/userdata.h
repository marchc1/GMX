#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/math/angle.h"
#include "gmx/math/matrix.h"
#include "gmx/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <optional>

// GMod's userdata on x64: a pointer to the value, then a type byte, then (for Vector, Angle and VMatrix) the value
// itself. Everything reads the value through the pointer, including binary modules, so GMX keeps the floats there and
// puts the doubles after them, in a userdata it makes bigger
//
//   Vector                                   VMatrix
//   +0   value pointer (-> +16)              +0    value pointer (-> +16)
//   +8   type                                +8    type
//   +16  float x, y, z                       +16   float m[4][4]
//   +32  double x, y, z                      +80   double m[4][4]
//
// The floats are what the game and modules read and write. GMX's doubles are valid while the floats are them rounded

namespace gmx::lua
{
	inline constexpr std::uint8_t TypeEntity = 9;
	inline constexpr std::uint8_t TypeVector = 10;
	inline constexpr std::uint8_t TypeAngle = 11;
	inline constexpr std::uint8_t TypeMatrix = 29;
	inline constexpr std::uint8_t TypePhysObj = 12;
	inline constexpr std::uint8_t TypeDamageInfo = 15;
	inline constexpr std::uint8_t TypeEffectData = 16;
	inline constexpr std::uint8_t TypeMoveData = 17;
	inline constexpr std::uint8_t TypeDLight = 32;
	inline constexpr std::uint8_t TypeLocomotion = 35;

	inline constexpr std::size_t ValueOffset = 0;
	inline constexpr std::size_t TypeOffset = 8;
	inline constexpr std::size_t InlineValueOffset = 16;

	/// What GMod asks NewUserdata for, for a Vector or an Angle
	inline constexpr std::size_t StockVectorSize = 0x20;

	inline constexpr std::size_t DoublesOffset = 32;
	inline constexpr std::size_t GmxVectorSize = DoublesOffset + 3 * sizeof(double);

	/// What GMod asks NewUserdata for, for a VMatrix (client.dll 0x18012e840 in 2026.09.17)
	inline constexpr std::size_t StockMatrixSize = 0x50;

	inline constexpr std::size_t MatrixDoublesOffset = 0x50;
	inline constexpr std::size_t GmxMatrixSize = MatrixDoublesOffset + 16 * sizeof(double);

	/// Fills the doubles of a fresh userdata with NaN, so the floats win until GMX writes it
	void MarkDoublesUnset(void* userdata);
	void MarkMatrixDoublesUnset(void* userdata);

	std::uint8_t TypeOf(const void* userdata);

	/// A Vector on the Lua stack
	class VectorRef
	{
	public:
		static std::optional<VectorRef> At(const Api& api, lua_State* L, int index);

		math::Vector3d Get() const;
		void Set(const math::Vector3d& value) const;

		bool HasDoubles() const { return doubles_ != nullptr; }
		/// The doubles are there and still the floats' value
		bool DoublesValid() const;
		math::Vector3f Floats() const { return {floats_[0], floats_[1], floats_[2]}; }

	private:
		VectorRef(float* floats, double* doubles) : floats_(floats), doubles_(doubles) {}

		float* floats_;
		double* doubles_;
	};

	/// metatable: stack index of the Vector metatable
	void PushVector(const Api& api, lua_State* L, const math::Vector3d& value, int metatable);

	/// A VMatrix on the Lua stack
	class MatrixRef
	{
	public:
		static std::optional<MatrixRef> At(const Api& api, lua_State* L, int index);

		/// The doubles while the floats are still them, else the floats
		math::Matrix4x4d Get() const;
		void Set(const math::Matrix4x4d& value) const;

		math::Vector3d Translation() const { return Get().Translation(); }
		void SetTranslation(const math::Vector3d& translation) const;

		float* Floats() const { return floats_; }

	private:
		MatrixRef(float* floats, double* doubles) : floats_(floats), doubles_(doubles) {}
		friend void PushMatrix(const Api& api, lua_State* L, const math::Matrix4x4d& value, int metatable);

		float* floats_;
		double* doubles_;
	};

	/// metatable: stack index of the VMatrix metatable
	void PushMatrix(const Api& api, lua_State* L, const math::Matrix4x4d& value, int metatable);

	std::optional<math::Angle> AngleAt(const Api& api, lua_State* L, int index);

	/// The CBaseHandle an Entity userdata holds
	std::optional<std::uint32_t> EntityHandleAt(const Api& api, lua_State* L, int index);

	/// What a userdata of that type's value pointer points at, like a PhysObj's IPhysicsObject. Null for any other
	/// value: Lua can pass anything where a method's self goes
	void* ValueAt(const Api& api, lua_State* L, int index, std::uint8_t type);
}
