// shaderinc <out.inc> <shader name> <source dir>...: writes the combo index header a Source shader's C++ includes, from
// its .fxc. Later source directories replace files of the same name in earlier ones

#include "gmx/shaders/combo_spec.h"
#include "gmx/shaders/index_header.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

int main(int argc, char** argv)
{
	if (argc < 4)
	{
		std::fputs("usage: shaderinc <out.inc> <shader name> <source dir>...\n", stderr);
		return 2;
	}

	std::filesystem::path output = argv[1];
	std::string shaderName = argv[2];
	std::vector<std::filesystem::path> directories(argv + 3, argv + argc);

	gmx::shaders::SourceReader read = [&directories](std::string_view fileName) -> std::optional<std::string> {
		for (auto it = directories.rbegin(); it != directories.rend(); ++it)
		{
			std::ifstream in(*it / fileName, std::ios::binary);
			if (!in)
				continue;
			std::ostringstream text;
			text << in.rdbuf();
			return text.str();
		}
		return std::nullopt;
	};

	std::string header;
	std::string file = gmx::shaders::FxcSourceFor(shaderName, read);
	if (file.empty())
	{
		// dx8 and older: vsh_prep and psh_prep headers, or nothing when the shader has no source here
		auto text = read(shaderName + ".vsh");
		if (!text)
			text = read(shaderName + ".psh");
		if (text)
		{
			auto spec = gmx::shaders::ComboSpec::ParseAsm(*text);
			header = gmx::shaders::IndexHeader(shaderName, &spec);
		}
		else
			header = gmx::shaders::IndexHeader(shaderName, nullptr);
	}
	else
	{
		auto spec = gmx::shaders::ComboSpec::Parse(shaderName, file, read);
		if (!spec)
		{
			std::fprintf(stderr, "shaderinc: %s\n", spec.error().c_str());
			return 1;
		}
		header = gmx::shaders::IndexHeader(shaderName, &*spec);
	}

	// unchanged headers keep their time, so the C++ that includes them doesn't rebuild
	{
		std::ifstream in(output, std::ios::binary);
		std::ostringstream existing;
		if (in)
			existing << in.rdbuf();
		if (in && existing.str() == header)
			return 0;
	}
	std::filesystem::create_directories(output.parent_path());
	std::ofstream out(output, std::ios::binary);
	out << header;
	return out ? 0 : 1;
}
