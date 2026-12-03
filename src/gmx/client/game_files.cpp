#include "gmx/client/game_files.h"

#include "gmx/log.h"

#include <windows.h>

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
		static void* files = [] {
			auto* module = GetModuleHandleA("filesystem_stdio.dll");
			auto create = module ? reinterpret_cast<void* (*)(const char*, int*)>(GetProcAddress(module, "CreateInterface")) : nullptr;
			return create ? create("VBaseFileSystem011", nullptr) : nullptr;
		}();
		if (!files)
			return std::nullopt;
		auto* handle = Virtual<void* (*)(void*, const char*, const char*, const char*)>(files, 2)(files, name.c_str(), "rb", "GAME");
		if (!handle)
			return std::nullopt;
		Virtual<void (*)(void*, void*, int, int)>(files, 4)(files, handle, 0, 2);
		auto size = Virtual<unsigned (*)(void*, void*)>(files, 5)(files, handle);
		Virtual<void (*)(void*, void*, int, int)>(files, 4)(files, handle, 0, 0);
		// a read can stop short, in VPKs
		std::vector<std::uint8_t> bytes(size);
		std::size_t got = 0;
		while (got < bytes.size())
		{
			auto read = Virtual<int (*)(void*, void*, int, void*)>(files, 0)(files, bytes.data() + got, static_cast<int>(bytes.size() - got), handle);
			if (read <= 0)
				break;
			got += static_cast<std::size_t>(read);
		}
		Virtual<void (*)(void*, void*)>(files, 3)(files, handle);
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
