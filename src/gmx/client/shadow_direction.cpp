#include "gmx/client/shadow_direction.h"

#include "gmx/memory/code.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <string>
#include <string_view>

namespace gmx::client
{
	namespace
	{
		/// CCommand: argc, the first argument's length, the argument and argv buffers, then argv
		struct Command
		{
			int argc = 0;
			int argv0Size = 0;
			char argSBuffer[512] = {};
			char argvBuffer[512] = {};
			const char* argv[64] = {};
		};
		// r_shadowdir reads its first argument at 0x410 (client.dll 0x1802258ea in 2026.09.17)
		static_assert(offsetof(Command, argv) + sizeof(const char*) == 0x410);

		using CommandFn = void (*)(const Command& command);

		CommandFn& Callback()
		{
			static CommandFn callback = nullptr;
			return callback;
		}

		constexpr std::string_view CommandName = "r_shadowdir";
		/// lea rdx, [rip + name] in ConCommand's constructor call, and lea r8, [rip + callback] up to this far before it
		constexpr std::array<std::byte, 3> LeaRdx = {std::byte{0x48}, std::byte{0x8D}, std::byte{0x15}};
		constexpr std::array<std::byte, 3> LeaR8 = {std::byte{0x4C}, std::byte{0x8D}, std::byte{0x05}};
		constexpr std::size_t CallbackReach = 32;
	}

	bool SetShadowDirection(const math::Vector3d& direction)
	{
		auto callback = Callback();
		if (!callback)
			return false;
		std::array<std::string, 3> values{std::format("{:.6f}", direction.x), std::format("{:.6f}", direction.y), std::format("{:.6f}", direction.z)};
		Command command;
		command.argc = 4;
		command.argv0Size = static_cast<int>(CommandName.size());
		command.argv[0] = CommandName.data();
		for (std::size_t i = 0; i < values.size(); ++i)
			command.argv[i + 1] = values[i].c_str();
		callback(command);
		return true;
	}

	std::expected<void, std::string> ShadowDirectionPatch::Apply(const ModuleImage& image)
	{
		// the name, a whole string
		std::string terminated(CommandName);
		terminated.push_back('\0');
		auto bytes = std::as_bytes(std::span(terminated.data(), terminated.size()));
		std::uintptr_t name = 0;
		for (auto at = std::ranges::search(image.image, bytes); !at.empty(); at = std::ranges::search(std::span(at.end(), image.image.end()), bytes))
		{
			if (at.begin() != image.image.begin() && *(at.begin() - 1) == std::byte{0})
			{
				name = reinterpret_cast<std::uintptr_t>(&*at.begin());
				break;
			}
		}
		if (!name)
			return std::unexpected("no r_shadowdir string");

		const auto* code = image.code.data();
		std::uintptr_t callback = 0;
		for (std::size_t i = CallbackReach; i + 7 <= image.code.size(); ++i)
		{
			if (!std::equal(LeaRdx.begin(), LeaRdx.end(), code + i))
				continue;
			auto at = reinterpret_cast<std::uintptr_t>(code + i);
			if (RelativeTarget(at + 3) != name)
				continue;
			for (std::size_t back = 7; back <= CallbackReach; ++back)
			{
				if (std::equal(LeaR8.begin(), LeaR8.end(), code + i - back))
				{
					callback = RelativeTarget(at - back + 3);
					break;
				}
			}
			break;
		}
		if (!callback)
			return std::unexpected("r_shadowdir's callback wasn't found");
		Callback() = reinterpret_cast<CommandFn>(callback);
		return {};
	}
}
