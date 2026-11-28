#include "gmx/lua/userdata.h"

#include "gmx/mirror/mirror.h"

#include <cstring>
#include <limits>

namespace gmx::lua
{
	namespace
	{
		std::byte* Bytes(void* userdata)
		{
			return static_cast<std::byte*>(userdata);
		}

		void* ValueOf(void* userdata)
		{
			void* value;
			std::memcpy(&value, Bytes(userdata) + ValueOffset, sizeof(value));
			return value;
		}

		void* UserdataOfType(const Api& api, lua_State* L, int index, std::uint8_t type)
		{
			if (api.type(L, index) != Userdata)
				return nullptr;
			auto userdata = api.touserdata(L, index);
			if (!userdata || TypeOf(userdata) != type)
				return nullptr;
			return userdata;
		}
	}

	void MarkDoublesUnset(void* userdata)
	{
		auto nan = std::numeric_limits<double>::quiet_NaN();
		auto doubles = reinterpret_cast<double*>(Bytes(userdata) + DoublesOffset);
		doubles[0] = nan;
		doubles[1] = nan;
		doubles[2] = nan;
	}

	void MarkMatrixDoublesUnset(void* userdata)
	{
		auto nan = std::numeric_limits<double>::quiet_NaN();
		auto doubles = reinterpret_cast<double*>(Bytes(userdata) + MatrixDoublesOffset);
		for (int i = 0; i < 16; ++i)
			doubles[i] = nan;
	}

	std::uint8_t TypeOf(const void* userdata)
	{
		return static_cast<std::uint8_t>(static_cast<const std::byte*>(userdata)[TypeOffset]);
	}

	std::optional<VectorRef> VectorRef::At(const Api& api, lua_State* L, int index)
	{
		auto userdata = UserdataOfType(api, L, index, TypeVector);
		if (!userdata)
			return std::nullopt;

		auto floats = static_cast<float*>(ValueOf(userdata));
		if (!floats)
			return std::nullopt;

		bool inline_ = floats == reinterpret_cast<float*>(Bytes(userdata) + InlineValueOffset);
		double* doubles = nullptr;
		if (inline_ && api.objlen(L, index) >= GmxVectorSize)
			doubles = reinterpret_cast<double*>(Bytes(userdata) + DoublesOffset);
		return VectorRef(floats, doubles);
	}

	bool VectorRef::DoublesValid() const
	{
		return doubles_ && !mirror::Diverged(math::Vector3d{doubles_[0], doubles_[1], doubles_[2]}, Floats());
	}

	math::Vector3d VectorRef::Get() const
	{
		math::Vector3f floats{floats_[0], floats_[1], floats_[2]};
		if (!doubles_)
			return mirror::Widen(floats);

		// the floats changed without GMX: a module, or the game's own float code
		math::Vector3d value{doubles_[0], doubles_[1], doubles_[2]};
		if (mirror::Resolve(value, floats) == mirror::Resolution::Adopted)
		{
			doubles_[0] = value.x;
			doubles_[1] = value.y;
			doubles_[2] = value.z;
		}
		return value;
	}

	void VectorRef::Set(const math::Vector3d& value) const
	{
		auto narrowed = mirror::Narrow(value);
		floats_[0] = narrowed.x;
		floats_[1] = narrowed.y;
		floats_[2] = narrowed.z;
		if (doubles_)
		{
			doubles_[0] = value.x;
			doubles_[1] = value.y;
			doubles_[2] = value.z;
		}
	}

	void PushVector(const Api& api, lua_State* L, const math::Vector3d& value, int metatable)
	{
		if (metatable < 0 && metatable > RegistryIndex)
			metatable = api.gettop(L) + metatable + 1;

		auto userdata = api.newuserdata(L, GmxVectorSize);
		auto inlineValue = Bytes(userdata) + InlineValueOffset;
		std::memcpy(Bytes(userdata) + ValueOffset, &inlineValue, sizeof(inlineValue));
		Bytes(userdata)[TypeOffset] = static_cast<std::byte>(TypeVector);

		auto floats = reinterpret_cast<float*>(inlineValue);
		auto narrowed = mirror::Narrow(value);
		floats[0] = narrowed.x;
		floats[1] = narrowed.y;
		floats[2] = narrowed.z;
		auto doubles = reinterpret_cast<double*>(Bytes(userdata) + DoublesOffset);
		doubles[0] = value.x;
		doubles[1] = value.y;
		doubles[2] = value.z;

		api.pushvalue(L, metatable);
		api.setmetatable(L, -2);
	}

	std::optional<MatrixRef> MatrixRef::At(const Api& api, lua_State* L, int index)
	{
		auto userdata = UserdataOfType(api, L, index, TypeMatrix);
		if (!userdata)
			return std::nullopt;
		auto floats = static_cast<float*>(ValueOf(userdata));
		if (!floats)
			return std::nullopt;
		bool inline_ = floats == reinterpret_cast<float*>(Bytes(userdata) + InlineValueOffset);
		double* doubles = nullptr;
		if (inline_ && api.objlen(L, index) >= GmxMatrixSize)
			doubles = reinterpret_cast<double*>(Bytes(userdata) + MatrixDoublesOffset);
		return MatrixRef(floats, doubles);
	}

	math::Matrix4x4d MatrixRef::Get() const
	{
		math::Matrix4x4d value;
		bool valid = doubles_ != nullptr;
		for (int i = 0; i < 16 && valid; ++i)
			valid = mirror::SameBits(mirror::Narrow(doubles_[i]), floats_[i]);
		for (int i = 0; i < 16; ++i)
			value.m[i / 4][i % 4] = valid ? doubles_[i] : floats_[i];
		return value;
	}

	void MatrixRef::Set(const math::Matrix4x4d& value) const
	{
		for (int i = 0; i < 16; ++i)
		{
			floats_[i] = mirror::Narrow(value.m[i / 4][i % 4]);
			if (doubles_)
				doubles_[i] = value.m[i / 4][i % 4];
		}
	}

	void MatrixRef::SetTranslation(const math::Vector3d& translation) const
	{
		auto value = Get();
		value.SetTranslation(translation);
		Set(value);
	}

	void PushMatrix(const Api& api, lua_State* L, const math::Matrix4x4d& value, int metatable)
	{
		if (metatable < 0 && metatable > RegistryIndex)
			metatable = api.gettop(L) + metatable + 1;

		auto userdata = api.newuserdata(L, GmxMatrixSize);
		auto inlineValue = Bytes(userdata) + InlineValueOffset;
		std::memcpy(Bytes(userdata) + ValueOffset, &inlineValue, sizeof(inlineValue));
		Bytes(userdata)[TypeOffset] = static_cast<std::byte>(TypeMatrix);
		MatrixRef(reinterpret_cast<float*>(inlineValue), reinterpret_cast<double*>(Bytes(userdata) + MatrixDoublesOffset)).Set(value);

		api.pushvalue(L, metatable);
		api.setmetatable(L, -2);
	}

	std::optional<math::Angle> AngleAt(const Api& api, lua_State* L, int index)
	{
		auto userdata = UserdataOfType(api, L, index, TypeAngle);
		if (!userdata)
			return std::nullopt;
		auto floats = static_cast<const float*>(ValueOf(userdata));
		if (!floats)
			return std::nullopt;
		return math::Angle{floats[0], floats[1], floats[2]};
	}

	std::optional<std::uint32_t> EntityHandleAt(const Api& api, lua_State* L, int index)
	{
		auto userdata = UserdataOfType(api, L, index, TypeEntity);
		if (!userdata)
			return std::nullopt;
		auto handle = static_cast<const std::uint32_t*>(ValueOf(userdata));
		if (!handle)
			return std::nullopt;
		return *handle;
	}

	void* ValueAt(const Api& api, lua_State* L, int index)
	{
		if (api.type(L, index) != Userdata)
			return nullptr;
		auto userdata = api.touserdata(L, index);
		return userdata ? ValueOf(userdata) : nullptr;
	}
}
