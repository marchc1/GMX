#include "gmx/shaders/embedded_sources.h"

#include "gmx/shaders/shader_cache.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <string>

namespace gmx::shaders
{
	namespace
	{
		const EmbeddedSource* table_ = nullptr;
		int count_ = 0;

		std::string Lower(std::string_view text)
		{
			std::string out(text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		// later entries win, so GMX's own files replace the SDK's
		const std::map<std::string, int, std::less<>>& Index()
		{
			static const std::map<std::string, int, std::less<>> index = [] {
				std::map<std::string, int, std::less<>> files;
				for (int i = 0; i < count_; i++)
					files[Lower(table_[i].fileName)] = table_[i].resourceId;
				return files;
			}();
			return index;
		}

		HMODULE TableModule()
		{
			HMODULE module = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(table_), &module);
			return module;
		}
	}

	void SetEmbeddedSourceTable(const EmbeddedSource* table, int count)
	{
		table_ = table;
		count_ = count;
	}

	SourceReader EmbeddedSources()
	{
		return [](std::string_view fileName) -> std::optional<std::string> {
			const auto& index = Index();
			auto it = index.find(Lower(fileName));
			if (it == index.end())
				return std::nullopt;

			HMODULE module = TableModule();
			// RT_RCDATA
			HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(it->second), MAKEINTRESOURCEW(10));
			HGLOBAL loaded = resource ? LoadResource(module, resource) : nullptr;
			const void* data = loaded ? LockResource(loaded) : nullptr;
			if (!data)
				return std::nullopt;
			return std::string(static_cast<const char*>(data), SizeofResource(module, resource));
		};
	}

	std::uint64_t EmbeddedSourcesHash()
	{
		auto read = EmbeddedSources();
		std::uint64_t hash = Hash("");
		for (const auto& [fileName, resourceId] : Index())
		{
			hash = Hash(fileName, hash);
			hash = Hash(read(fileName).value_or(""), hash);
		}
		return hash;
	}
}
