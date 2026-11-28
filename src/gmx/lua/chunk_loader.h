#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/patching/patch.h"

#include <optional>
#include <string>
#include <string_view>

// lua_shared compiles every chunk through luaL_loadbufferx, so this is where GMX can change a chunk's source as it
// loads. Rewriters run in the order they were added, each on what the one before it gave back

namespace gmx::lua
{
	/// The chunk's new source, or nothing to leave it alone
	using ChunkRewriter = std::optional<std::string> (*)(lua_State* L, std::string_view chunk, std::string_view source);

	void AddChunkRewriter(ChunkRewriter rewriter);

	class ChunkLoaderPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua chunk loader"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
