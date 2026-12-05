#include "gmx/shaders/shader_cache.h"

#include <cstring>
#include <format>
#include <fstream>
#include <system_error>

namespace gmx::shaders
{
	namespace
	{
		constexpr char Magic[4] = {'G', 'M', 'X', 'S'};

		template <class T>
		bool Read(std::ifstream& in, T& value)
		{
			return static_cast<bool>(in.read(reinterpret_cast<char*>(&value), sizeof(value)));
		}

		template <class T>
		void Write(std::ofstream& out, const T& value)
		{
			out.write(reinterpret_cast<const char*>(&value), sizeof(value));
		}
	}

	std::uint64_t Hash(std::string_view data, std::uint64_t seed)
	{
		std::uint64_t hash = seed;
		for (unsigned char c : data)
		{
			hash ^= c;
			hash *= 1099511628211ull;
		}
		return hash;
	}

	ShaderCache::ShaderCache(std::filesystem::path directory, std::uint64_t version)
		: directory_(std::move(directory)), versionDirectory_(directory_ / std::format("{:016x}", version))
	{
	}

	std::filesystem::path ShaderCache::File(std::string_view shaderName, std::int64_t staticIndex) const
	{
		return versionDirectory_ / shaderName / std::format("{}.bin", staticIndex);
	}

	std::optional<CompiledStatic> ShaderCache::Load(std::string_view shaderName, std::int64_t staticIndex) const
	{
		std::ifstream in(File(shaderName, staticIndex), std::ios::binary);
		if (!in)
			return std::nullopt;

		char magic[4] = {};
		std::uint32_t count = 0;
		if (!in.read(magic, sizeof(magic)) || std::memcmp(magic, Magic, sizeof(Magic)) != 0 || !Read(in, count) || count > 1u << 20)
			return std::nullopt;

		CompiledStatic compiled;
		compiled.dynamics.resize(count);
		for (auto& code : compiled.dynamics)
		{
			std::uint32_t size = 0;
			if (!Read(in, size) || size > 1u << 24)
				return std::nullopt;
			code.resize(size);
			if (size && !in.read(reinterpret_cast<char*>(code.data()), size))
				return std::nullopt;
		}
		return compiled;
	}

	void ShaderCache::Store(std::string_view shaderName, std::int64_t staticIndex, const CompiledStatic& compiled) const
	{
		auto file = File(shaderName, staticIndex);
		std::error_code error;
		std::filesystem::create_directories(file.parent_path(), error);

		// written under another name first, a half written file never gets read
		auto partial = file;
		partial += ".partial";
		{
			std::ofstream out(partial, std::ios::binary | std::ios::trunc);
			if (!out)
				return;
			out.write(Magic, sizeof(Magic));
			Write(out, static_cast<std::uint32_t>(compiled.dynamics.size()));
			for (const auto& code : compiled.dynamics)
			{
				Write(out, static_cast<std::uint32_t>(code.size()));
				out.write(reinterpret_cast<const char*>(code.data()), static_cast<std::streamsize>(code.size()));
			}
			if (!out)
				return;
		}
		std::filesystem::rename(partial, file, error);
	}

	void ShaderCache::RemoveOtherVersions() const
	{
		std::error_code error;
		for (const auto& entry : std::filesystem::directory_iterator(directory_, error))
			if (entry.is_directory() && entry.path() != versionDirectory_)
				std::filesystem::remove_all(entry.path(), error);
	}
}
