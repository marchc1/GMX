#pragma once

#include "gmx/patching/site.h"

#include <cstdint>

// The filesystem's sites for GMX maps' files (map_files_patch.h): filesystem_stdio.dll, or dedicated_srv.so on
// 64-bit Linux. IBaseFileSystem's slots serve the level switch too (level_switch_sites.h)

namespace gmx::engine::sites
{
	// IFileSystem: AddSearchPath, GetSearchPath, OpenEx
	inline constexpr Site AddSearchPath = Site("CFileSystem_Stdio::AddSearchPath")
		.InVTable("CFileSystem_Stdio")
		.WithSlot(Windows64, 7)
		.WithSlot(LinuxDev64, 7);
	inline constexpr Value<int> GetSearchPathSlot = Value<int>("IFileSystem::GetSearchPath slot").With(Windows64, 13).With(LinuxDev64, 13);
	inline constexpr Site OpenEx = Site("CFileSystem_Stdio::OpenEx")
		.InVTable("CFileSystem_Stdio")
		.WithSlot(Windows64, 69)
		.WithSlot(LinuxDev64, 69);

	/// IBaseFileSystem, the second base, 8 bytes into the object. InVTable below takes it as a number, not per build
	inline constexpr Value<std::uint32_t> BaseFileSystemOffset = Value<std::uint32_t>("CFileSystem_Stdio's IBaseFileSystem")
		.With(Windows64, 8).With(LinuxDev64, 8);
	// IBaseFileSystem: Read, Write, Open, Close, Seek(file, position, FILESYSTEM_SEEK_HEAD)
	inline constexpr Value<int> BaseFileSystemReadSlot = Value<int>("IBaseFileSystem::Read slot").With(Windows64, 0).With(LinuxDev64, 0);
	inline constexpr Value<int> BaseFileSystemOpenSlot = Value<int>("IBaseFileSystem::Open slot").With(Windows64, 2).With(LinuxDev64, 2);
	inline constexpr Value<int> BaseFileSystemCloseSlot = Value<int>("IBaseFileSystem::Close slot").With(Windows64, 3).With(LinuxDev64, 3);
	inline constexpr Value<int> BaseFileSystemSeekSlot = Value<int>("IBaseFileSystem::Seek slot").With(Windows64, 4).With(LinuxDev64, 4);
	inline constexpr Value<int> BaseFileSystemTellSlot = Value<int>("IBaseFileSystem::Tell slot").With(Windows64, 5).With(LinuxDev64, 5);
	inline constexpr Site BaseFileSystemOpen = Site("CFileSystem_Stdio::Open")
		.InVTable("CFileSystem_Stdio", 8)
		.WithSlot(Windows64, 2)
		.WithSlot(LinuxDev64, 2);
}
