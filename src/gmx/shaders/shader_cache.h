#pragma once

#include "gmx/shaders/shader_compiler.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

// Compiled static combos on disk. directory/<version>/<shader>/<static>.bin, where
// version changes with the sources and the compiler, and other versions are deleted

namespace gmx::shaders
{
	class ShaderCache
	{
	public:
		ShaderCache(std::filesystem::path directory, std::uint64_t version);

		std::optional<CompiledStatic> Load(std::string_view shaderName, std::int64_t staticIndex) const;
		void Store(std::string_view shaderName, std::int64_t staticIndex, const CompiledStatic& compiled) const;

		/// Deletes the cache of every other version
		void RemoveOtherVersions() const;

		const std::filesystem::path& Directory() const { return versionDirectory_; }

	private:
		std::filesystem::path File(std::string_view shaderName, std::int64_t staticIndex) const;

		std::filesystem::path directory_;
		std::filesystem::path versionDirectory_;
	};

	/// FNV-1a, for cache versions
	std::uint64_t Hash(std::string_view data, std::uint64_t seed = 14695981039346656037ull);
}
