#pragma once

#include "gmx/patching/patch.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>

// Some addons hold positions to stock's world. They clamp them to +-16,384, or send them as 32-bit floats, which
// are a whole unit apart from 16.7M units out. On a GMX server and its clients those lines are changed as the files
// load (lua/chunk_loader.h).
// Each fix names the exact text it changes. A file that doesn't have each of them exactly once is a version GMX
// doesn't know, so it's left alone and the log says so

namespace gmx::lua
{
	struct SourceEdit
	{
		std::string_view find;
		std::string_view replace;
	};

	struct AddonFix
	{
		std::string_view addon;
		/// From the addon's lua folder, "lua/wire/wireshared.lua"
		std::string_view file;
		std::span<const SourceEdit> edits;
	};

	std::span<const AddonFix> AddonFixes();

	/// Chunk names are the file's path, from wherever the game found it: "addons/wire/lua/...", "lua/...", "@lua/..."
	bool FixesChunk(const AddonFix& fix, std::string_view chunk);

	/// Nothing when an edit's text isn't there exactly once
	std::optional<std::string> ApplyFix(const AddonFix& fix, std::string_view source);

	class AddonFixesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua addon fixes"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
