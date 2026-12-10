#include "gmx/patching/site.h"

#include "gmx/log.h"
#include "gmx/platform/rtti.h"

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>

namespace gmx
{
	namespace detail
	{
		void NoteBorrowed(std::string_view name, const Target& from, const Target& build)
		{
			static std::mutex mutex;
			static std::set<std::string, std::less<>> noted;
			std::lock_guard lock(mutex);
			if (!noted.emplace(name).second)
				return;
			Log::Warning("{}: nothing for branch {}, using the entry for {}", name, NameOf(build.branch), Describe(from));
		}
	}

	namespace
	{
		std::span<const std::byte> BytesAt(std::uintptr_t address, std::size_t size)
		{
			return {reinterpret_cast<const std::byte*>(address), size};
		}

		/// A class's vtable, looked up once per module: many sites share one
		std::expected<const std::uintptr_t*, std::string> VTableOf(const ModuleImage& image, std::string_view className,
			std::uint32_t baseOffset)
		{
			static std::mutex mutex;
			static std::map<std::tuple<std::uintptr_t, std::string, std::uint32_t>, const std::uintptr_t*, std::less<>> found;
			std::lock_guard lock(mutex);
			auto key = std::make_tuple(image.base, std::string(className), baseOffset);
			if (auto known = found.find(key); known != found.end())
				return known->second;
			auto vtable = platform::FindVTable(image, className, baseOffset);
			if (vtable)
				found.emplace(std::move(key), *vtable);
			return vtable;
		}
	}

	std::expected<Found, std::string> Site::Search(std::span<const std::byte> range, const Target& build) const
	{
		auto pick = signatures_.For(build);
		if (pick.values.empty())
			return std::unexpected(std::format("{}: no pattern for {}", name_, Describe(build)));

		std::string errors;
		for (std::size_t i = 0; i < pick.values.size(); ++i)
		{
			const auto& entry = *pick.values[i];
			auto signature = Signature::Parse(entry.pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", name_, signature.error()));
			auto found = signature->FindUnique(range);
			if (!found)
			{
				errors += std::format("{}{} ({})", errors.empty() ? "" : "; ", found.error(), Describe(pick.targets[i]));
				continue;
			}
			if (pick.borrowed)
				detail::NoteBorrowed(name_, pick.targets[i], build);
			auto match = reinterpret_cast<std::uintptr_t>(range.data()) + *found;
			return Found(name_, match - entry.at, match, std::move(*signature));
		}
		return std::unexpected(std::format("{}: {}", name_, errors));
	}

	std::expected<Found, std::string> Site::ResolveIn(std::span<const std::byte> range, const Target& build) const
	{
		return Search(range, build);
	}

	std::expected<Found, std::string> Site::ResolveAt(std::uintptr_t address, const Target& build) const
	{
		auto pick = signatures_.For(build);
		if (pick.values.empty())
		{
			if (!signatures_.Empty())
				return std::unexpected(std::format("{}: no pattern for {}", name_, Describe(build)));
			return Found(name_, address, address, std::nullopt);
		}

		for (std::size_t i = 0; i < pick.values.size(); ++i)
		{
			const auto& entry = *pick.values[i];
			auto signature = Signature::Parse(entry.pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", name_, signature.error()));
			auto match = address + entry.at;
			if (!signature->MatchesStartOf(BytesAt(match, signature->Size())))
				continue;
			if (pick.borrowed)
				detail::NoteBorrowed(name_, pick.targets[i], build);
			return Found(name_, address, match, std::move(*signature));
		}
		return std::unexpected(std::format("{} doesn't look as expected", name_));
	}

	std::expected<Found, std::string> Site::Resolve(const ModuleImage& image, const Target& build) const
	{
		if (className_.empty())
			return Search(image.code, build);

		auto vtable = VTableOf(image, className_, baseOffset_);
		if (!vtable)
			return std::unexpected(std::format("{}: {}", name_, vtable.error()));
		auto slots = slots_.For(build);
		if (slots.values.empty())
			return std::unexpected(std::format("{}: no {} slot for {}", name_, className_, Describe(build)));
		if (slots.borrowed)
			detail::NoteBorrowed(name_, slots.targets.front(), build);
		return ResolveAt((*vtable)[*slots.values.front()], build);
	}
}
