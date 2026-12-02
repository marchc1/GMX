#pragma once

#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>

// A VMT material: its shader and parameters. Keys are lower case, blocks inside it (proxies) are left out. A patch
// material names the material it includes, and its insert and replace blocks are its parameters

namespace gmx::world
{
	struct Vmt
	{
		/// Lower case, as "vertexlitgeneric"
		std::string shader;
		std::map<std::string, std::string, std::less<>> parameters;
		/// A patch's material, as written ("materials/x/y.vmt")
		std::string include;

		std::optional<std::string_view> Get(std::string_view key) const;
		std::optional<double> Number(std::string_view key) const;
		bool Flag(std::string_view key) const;
	};

	std::expected<Vmt, std::string> ParseVmt(std::string_view text);

	/// A patch's parameters over the material it includes
	Vmt Patched(const Vmt& included, const Vmt& patch);
}
