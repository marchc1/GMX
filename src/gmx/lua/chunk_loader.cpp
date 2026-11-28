#include "gmx/lua/chunk_loader.h"

#include "gmx/hooking/detour.h"
#include "gmx/platform/module.h"

#include <format>
#include <optional>
#include <vector>

namespace gmx::lua
{
	namespace
	{
		using LoadBufferFn = int (*)(lua_State* L, const char* buffer, std::size_t size, const char* name, const char* mode);

		struct State
		{
			std::optional<Detour> detour;
			LoadBufferFn original = nullptr;
			std::vector<ChunkRewriter> rewriters;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		int LoadBufferHook(lua_State* L, const char* buffer, std::size_t size, const char* name, const char* mode)
		{
			auto& state = Current();
			if (!name || !buffer || state.rewriters.empty())
				return state.original(L, buffer, size, name, mode);

			std::optional<std::string> rewritten;
			for (auto rewriter : state.rewriters)
			{
				std::string_view source = rewritten ? std::string_view(*rewritten) : std::string_view(buffer, size);
				if (auto changed = rewriter(L, name, source))
					rewritten = std::move(*changed);
			}
			if (!rewritten)
				return state.original(L, buffer, size, name, mode);
			return state.original(L, rewritten->data(), rewritten->size(), name, mode);
		}
	}

	void AddChunkRewriter(ChunkRewriter rewriter)
	{
		Current().rewriters.push_back(rewriter);
	}

	std::expected<void, std::string> ChunkLoaderPatch::Apply(const ModuleImage& image)
	{
		auto* load = platform::FindExport(image, "luaL_loadbufferx");
		if (!load)
			return std::unexpected(std::format("{} doesn't export luaL_loadbufferx", image.name));
		auto detour = Detour::Create(load, reinterpret_cast<void*>(&LoadBufferHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto& state = Current();
		state.original = detour->Original<LoadBufferFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
