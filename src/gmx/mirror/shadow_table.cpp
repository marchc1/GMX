#include "gmx/mirror/shadow_table.h"

#include "gmx/mirror/mirror.h"

namespace gmx::mirror
{
	void ShadowTable::OnDivergence(DivergenceHandler handler)
	{
		onDivergence_ = std::move(handler);
	}

	void ShadowTable::Track(math::Vector3f* mirror, const Field& field, const void* owner)
	{
		Forget(mirror);
		entries_.emplace(mirror, Entry{.value = Widen(*mirror), .seen = *mirror, .field = &field, .owner = owner});
		byOwner_.emplace(owner, mirror);
	}

	void ShadowTable::Forget(math::Vector3f* mirror)
	{
		auto entry = entries_.find(mirror);
		if (entry == entries_.end())
			return;

		auto [begin, end] = byOwner_.equal_range(entry->second.owner);
		for (auto it = begin; it != end; ++it)
		{
			if (it->second == mirror)
			{
				byOwner_.erase(it);
				break;
			}
		}
		entries_.erase(entry);
	}

	void ShadowTable::ForgetOwner(const void* owner)
	{
		auto [begin, end] = byOwner_.equal_range(owner);
		for (auto it = begin; it != end; ++it)
			entries_.erase(it->second);
		byOwner_.erase(owner);
	}

	bool ShadowTable::Tracks(const math::Vector3f* mirror) const
	{
		return entries_.contains(const_cast<math::Vector3f*>(mirror));
	}

	math::Vector3d ShadowTable::Read(math::Vector3f* mirror)
	{
		auto entry = entries_.find(mirror);
		if (entry == entries_.end())
			return Widen(*mirror);

		std::size_t diverged = 0;
		Resolve(mirror, entry->second, diverged);
		return entry->second.value;
	}

	void ShadowTable::Write(math::Vector3f* mirror, const math::Vector3d& value)
	{
		auto entry = entries_.find(mirror);
		if (entry == entries_.end())
		{
			*mirror = Narrow(value);
			return;
		}
		Store(entry->second.value, *mirror, value);
		entry->second.seen = *mirror;
	}

	void ShadowTable::Accept(math::Vector3f* mirror, const math::Vector3d& value)
	{
		auto entry = entries_.find(mirror);
		if (entry == entries_.end())
			return;
		entry->second.value = value;
		entry->second.seen = *mirror;
	}

	void ShadowTable::Expect(math::Vector3f* mirror, const math::Vector3f& written, const math::Vector3d& value)
	{
		auto entry = entries_.find(mirror);
		if (entry == entries_.end())
			return;
		// the write won't change the float
		if (SameBits(written, entry->second.seen) && SameBits(*mirror, entry->second.seen))
		{
			entry->second.value = value;
			entry->second.expected.reset();
			return;
		}
		entry->second.expected = std::pair{written, value};
	}

	std::size_t ShadowTable::Sweep()
	{
		std::size_t diverged = 0;
		for (auto& [mirror, entry] : entries_)
			Resolve(mirror, entry, diverged);
		return diverged;
	}

	void ShadowTable::Resolve(math::Vector3f* mirror, Entry& entry, std::size_t& diverged)
	{
		if (SameBits(*mirror, entry.seen))
			return;

		auto expected = std::exchange(entry.expected, std::nullopt);
		if (expected && SameBits(*mirror, expected->first))
		{
			entry.value = expected->second;
			entry.seen = *mirror;
			return;
		}

		auto before = entry.value;
		entry.value = Widen(*mirror);
		entry.seen = *mirror;

		++diverged;
		if (onDivergence_)
		{
			onDivergence_({.mirror = mirror, .field = entry.field, .owner = entry.owner, .before = before,
				.written = *mirror});
		}
	}
}
