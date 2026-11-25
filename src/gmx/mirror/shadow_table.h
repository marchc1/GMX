#pragma once

#include "gmx/math/vector.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <utility>
#include <string_view>
#include <unordered_map>

namespace gmx::mirror
{
	/// What a shadow stands for, like m_vecAbsOrigin. Lives as long as the table
	struct Field
	{
		std::string_view name;
	};

	struct Divergence
	{
		math::Vector3f* mirror = nullptr;
		const Field* field = nullptr;
		const void* owner = nullptr;
		math::Vector3d before;
		math::Vector3f written;
	};

	/// Doubles for float vectors the game owns, keyed by the float's address.
	/// A float is unconverted-written when it differs from the float last seen with the double, not from the double
	/// rounded: the game rounds its own way (vphysics goes through float metres)
	/// This is NOT thread safe
	class ShadowTable
	{
	public:
		using DivergenceHandler = std::function<void(const Divergence&)>;

		/// Called whenever a shadow adopts an unconverted write, on read or on sweep. It mustn't change the table
		void OnDivergence(DivergenceHandler handler);

		/// Starts from what the float holds now
		void Track(math::Vector3f* mirror, const Field& field, const void* owner);
		void Forget(math::Vector3f* mirror);
		void ForgetOwner(const void* owner);

		bool Tracks(const math::Vector3f* mirror) const;

		/// Untracked floats read as themselves
		math::Vector3d Read(math::Vector3f* mirror);
		/// Writes both
		void Write(math::Vector3f* mirror, const math::Vector3d& value);
		/// The game already wrote the float for this value, its own way
		void Accept(math::Vector3f* mirror, const math::Vector3d& value);
		/// The game is about to write this float for this value. Taken the next time the float changes, if it's to that, or now if it already is that
		void Expect(math::Vector3f* mirror, const math::Vector3f& written, const math::Vector3d& value);

		/// Resolves every shadow, so writes are seen even when nothing converted reads them. Returns how many diverged
		std::size_t Sweep();

		std::size_t Size() const { return entries_.size(); }

	private:
		struct Entry
		{
			math::Vector3d value;
			math::Vector3f seen;
			const Field* field = nullptr;
			const void* owner = nullptr;
			std::optional<std::pair<math::Vector3f, math::Vector3d>> expected;
		};

		void Resolve(math::Vector3f* mirror, Entry& entry, std::size_t& diverged);

		std::unordered_map<math::Vector3f*, Entry> entries_;
		std::unordered_multimap<const void*, math::Vector3f*> byOwner_;
		DivergenceHandler onDivergence_;
	};
}
