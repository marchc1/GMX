#pragma once

#include <cstdint>
#include <string>
#include <string_view>

// Which build of the game a site's entry was taken from. Any field may be Any; an entry fits a build when every field
// it names agrees with it

namespace gmx
{
	enum class Os : std::uint8_t
	{
		Any,
		Windows,
		Linux,
	};

	/// The Steam branch, from garrysmod/garrysmod.ver
	enum class Branch : std::uint8_t
	{
		Any,
		Public,
		Dev,
		Prerelease,
		X86_64,
	};

	enum class Arch : std::uint8_t
	{
		Any,
		X64,
		X86,
	};

	/// The game, or srcds: their engine and server binaries differ
	enum class Side : std::uint8_t
	{
		Any,
		Client,
		Dedicated,
	};

	struct Target
	{
		Os os = Os::Any;
		Branch branch = Branch::Any;
		Arch arch = Arch::Any;
		Side side = Side::Any;

		/// Every field this names agrees with build's
		constexpr bool Fits(const Target& build) const
		{
			return Agrees(os, build.os) && Agrees(branch, build.branch) && Agrees(arch, build.arch) && Agrees(side, build.side);
		}

		/// Fits build but for the branch: an entry from another branch, to try when none is from build's
		constexpr bool FitsOtherBranch(const Target& build) const
		{
			return Agrees(os, build.os) && Agrees(arch, build.arch) && Agrees(side, build.side) && !Agrees(branch, build.branch);
		}

		/// How many fields it names: the more, the more it is preferred
		constexpr int Specificity() const
		{
			return (os != Os::Any) + (branch != Branch::Any) + (arch != Arch::Any) + (side != Side::Any);
		}

	private:
		template <class E>
		static constexpr bool Agrees(E entry, E build)
		{
			return entry == E::Any || entry == build;
		}
	};

	/// Every 64-bit Windows build: the game's and srcds's binaries there were taken to be the same until one differs
	inline constexpr Target Windows64 = {Os::Windows, Branch::Any, Arch::X64, Side::Any};

	/// The 64-bit Linux dedicated server of the dev branch: where the Linux entries were taken from
	inline constexpr Target LinuxDev64 = {Os::Linux, Branch::Dev, Arch::X64, Side::Dedicated};

	/// The build GMX is running in
	const Target& CurrentTarget();

	std::string_view NameOf(Os os);
	std::string_view NameOf(Branch branch);
	std::string_view NameOf(Arch arch);
	std::string_view NameOf(Side side);

	/// "linux dev x64 dedicated", "any" for the fields left open
	std::string Describe(const Target& target);

	/// garrysmod.ver's branch line; Public for anything not known
	Branch BranchNamed(std::string_view name);
}
