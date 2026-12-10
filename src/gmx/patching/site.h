#pragma once

#include "gmx/memory/signature.h"
#include "gmx/patching/target.h"
#include "gmx/platform/module.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A place in a game binary, or a number taken from one, written down once for every build it's known in:
//
//	inline constexpr Site SpawnServer = Site("CGameServer::SpawnServer")
//		.WithSignature({Os::Windows, Branch::Any, Arch::X64}, "48 89 5C 24 08 ...")
//		.WithSignature({Os::Linux, Branch::Dev, Arch::X64, Side::Dedicated}, "55 48 89 E5 ...");
//
// The running build (CurrentTarget) takes the most specific entries that fit it. When none fits its branch, the entries
// of other branches for the same OS, arch and side are tried in turn, and the one that matched is logged: branches
// rarely differ. Nothing is borrowed across OS, arch or side

namespace gmx
{
	/// Entries for each build a thing is known in
	template <class T, std::size_t Capacity = 8>
	class PerTarget
	{
	public:
		constexpr void Add(const Target& target, const T& value)
		{
			if (count_ == Capacity)
				std::abort(); // a compile error where the entries are constexpr: raise Capacity
			entries_[count_++] = {target, value};
		}

		struct Pick
		{
			std::vector<const T*> values;
			std::vector<Target> targets;
			/// Taken from another branch
			bool borrowed = false;
		};

		/// The most specific entries that fit build, or, with none, those of other branches, most specific first
		Pick For(const Target& build) const
		{
			Pick pick;
			int best = -1;
			for (std::size_t i = 0; i < count_; ++i)
				if (entries_[i].target.Fits(build))
					best = std::max(best, entries_[i].target.Specificity());
			if (best >= 0)
			{
				for (std::size_t i = 0; i < count_; ++i)
					if (entries_[i].target.Fits(build) && entries_[i].target.Specificity() == best)
						Add(pick, i);
				return pick;
			}
			pick.borrowed = true;
			for (int specificity = 4; specificity >= 0; --specificity)
				for (std::size_t i = 0; i < count_; ++i)
					if (entries_[i].target.FitsOtherBranch(build) && entries_[i].target.Specificity() == specificity)
						Add(pick, i);
			return pick;
		}

		constexpr bool Empty() const { return count_ == 0; }

	private:
		struct Entry
		{
			Target target;
			T value{};
		};

		void Add(Pick& pick, std::size_t i) const
		{
			pick.values.push_back(&entries_[i].value);
			pick.targets.push_back(entries_[i].target);
		}

		std::array<Entry, Capacity> entries_{};
		std::size_t count_ = 0;
	};

	namespace detail
	{
		/// Logs, once per name, that an entry was taken from another branch
		void NoteBorrowed(std::string_view name, const Target& from, const Target& build);
	}

	/// A number that differs between builds: an offset, a vtable slot, a size
	template <class T>
	class Value
	{
	public:
		constexpr explicit Value(std::string_view name) : name_(name) {}

		constexpr Value With(const Target& target, T value) const
		{
			auto copy = *this;
			copy.entries_.Add(target, value);
			return copy;
		}

		std::string_view Name() const { return name_; }

		std::expected<T, std::string> Get(const Target& build = CurrentTarget()) const
		{
			auto pick = entries_.For(build);
			if (pick.values.empty())
				return std::unexpected(std::format("{}: not known for {}", name_, Describe(build)));
			if (pick.borrowed)
				detail::NoteBorrowed(name_, pick.targets.front(), build);
			return *pick.values.front();
		}

	private:
		std::string_view name_;
		PerTarget<T> entries_;
	};

	/// A pattern, and where in the site it starts
	struct SignatureEntry
	{
		std::string_view pattern;
		std::ptrdiff_t at = 0;
	};

	/// A site where it was found, with what its pattern's captures read there
	class Found
	{
	public:
		Found(std::string_view site, std::uintptr_t address, std::uintptr_t match, std::optional<Signature> signature)
			: site_(site), address_(address), match_(match), signature_(std::move(signature))
		{
		}

		/// The site itself: a function's start, or the instruction a pattern was written for
		std::uintptr_t Address() const { return address_; }
		/// Where its pattern starts
		std::uintptr_t Match() const { return match_; }

		/// A named capture's value: rel32 as the address it points at
		template <class T>
		std::expected<T, std::string> Capture(std::string_view name) const
		{
			if (!signature_)
				return std::unexpected(std::format("{}: no pattern to read '{}' from", site_, name));
			auto value = signature_->Read(match_, name);
			if (!value)
				return std::unexpected(std::format("{}: {}", site_, value.error()));
			return static_cast<T>(*value);
		}

	private:
		std::string_view site_;
		std::uintptr_t address_;
		std::uintptr_t match_;
		std::optional<Signature> signature_;
	};

	/// A function or instruction in a game binary: found by its pattern, or by its class's vtable slot (with the pattern,
	/// if any, checked there)
	class Site
	{
	public:
		constexpr explicit Site(std::string_view name) : name_(name) {}

		/// pattern starts at bytes into the site
		constexpr Site WithSignature(const Target& target, std::string_view pattern, std::ptrdiff_t at = 0) const
		{
			auto copy = *this;
			copy.signatures_.Add(target, {pattern, at});
			return copy;
		}

		/// Found through className's vtable (the one at baseOffset in its objects), at the slot WithSlot gives
		constexpr Site InVTable(std::string_view className, std::uint32_t baseOffset = 0) const
		{
			auto copy = *this;
			copy.className_ = className;
			copy.baseOffset_ = baseOffset;
			return copy;
		}

		constexpr Site WithSlot(const Target& target, int slot) const
		{
			auto copy = *this;
			copy.slots_.Add(target, slot);
			return copy;
		}

		std::string_view Name() const { return name_; }

		/// Searched for in the module's code, or taken from its vtable
		std::expected<Found, std::string> Resolve(const ModuleImage& image, const Target& build = CurrentTarget()) const;
		/// Searched for in range only: a site inside a function already found
		std::expected<Found, std::string> ResolveIn(std::span<const std::byte> range, const Target& build = CurrentTarget()) const;
		/// Known to be at address: its pattern is checked there
		std::expected<Found, std::string> ResolveAt(std::uintptr_t address, const Target& build = CurrentTarget()) const;

	private:
		std::expected<Found, std::string> Search(std::span<const std::byte> range, const Target& build) const;

		std::string_view name_;
		std::string_view className_;
		std::uint32_t baseOffset_ = 0;
		PerTarget<SignatureEntry> signatures_;
		PerTarget<int> slots_;
	};
}
