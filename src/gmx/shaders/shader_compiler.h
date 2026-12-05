#pragma once

#include "gmx/shaders/combo_spec.h"

#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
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
		explicit ShaderCompiler(SourceReader read);

		/// shaderName as the .vcs would be named ("lightmappedgeneric_ps30"). staticIndex is the one shaders pass the
		/// shader API, the static combo times the dynamic combo count
		std::expected<CompiledStatic, std::string> CompileStatic(std::string_view shaderName, std::int64_t staticIndex);

		/// The .fxc a shader name comes from: name.fxc, else lightmappedgeneric_ps30 from lightmappedgeneric_ps2x.fxc
		/// and _vs30 from _vs20.fxc, like Valve's build
		std::expected<std::string, std::string> SourceFile(std::string_view shaderName) const;

	private:
		struct Shader
		{
			std::string file;
			std::string profile;
			ComboSpec spec;
		};

		std::expected<Shader*, std::string> Find(std::string_view shaderName);

		SourceReader read_;
		std::mutex mutex_;
		std::map<std::string, Shader, std::less<>> shaders_;
	};
}
