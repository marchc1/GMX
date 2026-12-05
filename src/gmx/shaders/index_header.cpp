#include "gmx/shaders/index_header.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <format>

namespace gmx::shaders
{
	namespace
	{
		void WriteVar(std::string& out, const ComboVar& var)
		{
			out += std::format("private:\n\tint m_n{0};\n#ifdef _DEBUG\n\tbool m_b{0};\n#endif\npublic:\n", var.name);
			out += std::format("\tvoid Set{0}( int i )\n\t{{\n\t\tAssert( i >= {1} && i <= {2} );\n\t\tm_n{0} = i;\n"
				"#ifdef _DEBUG\n\t\tm_b{0} = true;\n#endif\n\t}}\n", var.name, var.min, var.max);
			out += std::format("\tvoid Set{0}( bool i )\n\t{{\n\t\tm_n{0} = i ? 1 : 0;\n#ifdef _DEBUG\n\t\tm_b{0} = true;\n#endif\n\t}}\n",
				var.name);
		}

		void WriteClass(std::string& out, const std::string& className, const std::vector<ComboVar>& vars, std::int64_t firstScale,
			const char* definedName)
		{
			out += std::format("class {}\n{{\n", className);
			for (const auto& var : vars)
				WriteVar(out, var);

			out += std::format("public:\n\t{}( )\n\t{{\n", className);
			for (const auto& var : vars)
			{
				bool given = !var.init.empty();
				out += std::format("#ifdef _DEBUG\n\t\tm_b{} = {};\n#endif // _DEBUG\n", var.name, given ? "true" : "false");
				out += std::format("\t\tm_n{} = {};\n", var.name, given ? var.init : "0");
			}
			out += "\t}\n\tint GetIndex()\n\t{\n";
			if (!vars.empty())
			{
				out += std::format("#ifdef _DEBUG\n\t\tbool {} = ", definedName);
				for (std::size_t i = 0; i < vars.size(); i++)
					out += std::format("{}m_b{}", i ? " && " : "", vars[i].name);
				out += std::format(";\n\t\tAssert( {} );\n#endif // _DEBUG\n", definedName);
			}
			// unsigned: lightmappedgeneric_ps30's static indexes go past 2^31, the shader API divides them as unsigned
			out += "\t\treturn (int)( ";
			std::int64_t scale = firstScale;
			for (const auto& var : vars)
			{
				out += std::format("( {}u * (unsigned)( m_n{} - {} ) ) + ", scale, var.name, var.min);
				scale *= var.Count();
			}
			out += "0u );\n\t}\n};\n";
		}

		std::string Lower(std::string_view text)
		{
			std::string out(text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}
	}

	std::string IndexHeader(std::string_view shaderName, const ComboSpec* spec)
	{
		std::string out = "#include \"shaderlib/cshader.h\"\n";
		if (!spec)
			return out;

		std::string name = Lower(shaderName);
		std::string prefix = name.find("_vs") != std::string::npos ? "vsh_" : "psh_";

		WriteClass(out, name + "_Static_Index", spec->Statics(), spec->DynamicCount(), "bAllStaticVarsDefined");
		out += "#define shaderStaticTest_" + name + " ";
		for (const auto& var : spec->Statics())
			if (var.init.empty())
				out += prefix + "forgot_to_set_static_" + var.name + " + ";
		out += "0\n";

		WriteClass(out, name + "_Dynamic_Index", spec->Dynamics(), 1, "bAllDynamicVarsDefined");
		out += "#define shaderDynamicTest_" + name + " ";
		for (const auto& var : spec->Dynamics())
			out += prefix + "forgot_to_set_dynamic_" + var.name + " + ";
		out += "0\n";
		return out;
	}
}
