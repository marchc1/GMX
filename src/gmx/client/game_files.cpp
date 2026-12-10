#include "gmx/client/game_files.h"

#include "gmx/engine/map_files_patch.h"
#include "gmx/engine/map_files_sites.h"
#include "gmx/log.h"
#include "gmx/platform/module.h"

#include <cctype>
#include <cstdlib>

namespace gmx::client
{
	namespace
	{
		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}
	}

	std::string Normalized(std::string_view name)
	{
		std::string out(name);
		for (auto& c : out)
			c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return out;
	}

	// IBaseFileSystem's Read, Open, Close, Seek and Tell. Size is overloaded, so its slot isn't certain
	std::optional<std::vector<std::uint8_t>> ReadGameFile(const std::string& name)
	{
		struct Files
		{
			bool known = false;
			int read = 0, open = 0, close = 0, seek = 0, tell = 0;
		};
		static const Files found = [] {
			Files unknown;
			auto read = engine::sites::BaseFileSystemReadSlot.Get();
			auto open = engine::sites::BaseFileSystemOpenSlot.Get();
			auto close = engine::sites::BaseFileSystemCloseSlot.Get();
			auto seek = engine::sites::BaseFileSystemSeekSlot.Get();
			auto tell = engine::sites::BaseFileSystemTellSlot.Get();
			if (!read || !open || !close || !seek || !tell)
				return unknown;
			return Files{true, *read, *open, *close, *seek, *tell};
		}();
		auto* files = engine::GameBaseFileSystem();
		if (!found.known || !files)
			return std::nullopt;
		auto* handle = Virtual<void* (*)(void*, const char*, const char*, const char*)>(files, found.open)(files, name.c_str(), "rb", "GAME");
		if (!handle)
			return std::nullopt;
		Virtual<void (*)(void*, void*, std::int64_t, int)>(files, found.seek)(files, handle, 0, 2);
		auto size = Virtual<unsigned (*)(void*, void*)>(files, found.tell)(files, handle);
		Virtual<void (*)(void*, void*, std::int64_t, int)>(files, found.seek)(files, handle, 0, 0);
		// a read can stop short, in VPKs
		std::vector<std::uint8_t> bytes(size);
		std::size_t got = 0;
		while (got < bytes.size())
		{
			auto read = Virtual<int (*)(void*, void*, int, void*)>(files, found.read)(files, bytes.data() + got, static_cast<int>(bytes.size() - got), handle);
			if (read <= 0)
				break;
			got += static_cast<std::size_t>(read);
		}
		Virtual<void (*)(void*, void*)>(files, found.close)(files, handle);
		if (got != bytes.size())
		{
			Log::Warning("game files: {} read {} of {} bytes", name, got, bytes.size());
			return std::nullopt;
		}
		return bytes;
	}

	std::optional<world::Vmt> LoadVmt(const std::string& path)
	{
		auto bytes = ReadGameFile(path);
		if (!bytes)
			return std::nullopt;
		auto vmt = world::ParseVmt(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
		if (!vmt)
			return std::nullopt;
		if (vmt->shader == "patch" && !vmt->include.empty())
		{
			auto included = LoadVmt(Normalized(vmt->include));
			if (!included)
				return std::nullopt;
			return world::Patched(*included, *vmt);
		}
		return *vmt;
	}

	std::optional<std::array<float, 3>> ColourOf(std::string_view value)
	{
		std::array<float, 3> rgb{};
		float scale = value.find('{') != std::string_view::npos ? 1.0f / 255.0f : 1.0f;
		std::string text(value);
		for (auto& c : text)
		{
			if (c == '[' || c == ']' || c == '{' || c == '}')
				c = ' ';
		}
		const char* at = text.c_str();
		char* end = nullptr;
		for (auto& component : rgb)
		{
			component = std::strtof(at, &end) * scale;
			if (end == at)
				return std::nullopt;
			at = end;
		}
		return rgb;
	}

}
