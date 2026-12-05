#pragma once

#include "gmx/shaders/combo_spec.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Compiles Source shader combos at run time with d3dcompiler_47, from .fxc sources instead of a .vcs

namespace gmx::shaders
{
	/// Bytecode for every dynamic combo of one static combo. Skipped combos are empty
	struct CompiledStatic
	{
		std::vector<std::vector<std::uint8_t>> dynamics;
	};

	class ShaderCompiler
	{
	public:
		/// Defines a shader is compiled with besides its combos, by its name
		using ExtraDefines = std::function<std::vector<std::pair<std::string, std::string>>(std::string_view shaderName)>;

		explicit ShaderCompiler(SourceReader read, ExtraDefines extra = {});

		/// shaderName as the .vcs would be named ("lightmappedgeneric_ps30"). staticIndex is the one shaders pass the
		/// shader API, the static combo times the dynamic combo count
		std::expected<CompiledStatic, std::string> CompileStatic(std::string_view shaderName, std::int64_t staticIndex);

		/// Changes when d3dcompiler_47.dll does (its PE timestamp and size), 0 when it isn't available
		static std::uint64_t CompilerVersion();

		/// The .fxc a shader name comes from (FxcSourceFor)
		std::expected<std::string, std::string> SourceFile(std::string_view shaderName) const;

	private:
		struct Shader
		{
			std::string file;
			std::string profile;
			std::string define;
			ComboSpec spec;
		};

		std::expected<Shader*, std::string> Find(std::string_view shaderName);

		SourceReader read_;
		ExtraDefines extra_;
		std::mutex mutex_;
		std::map<std::string, Shader, std::less<>> shaders_;
	};
}
