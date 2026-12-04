#pragma once

#include <string_view>

namespace gmx::client
{
	inline constexpr std::string_view DxvkCheckOption = "-gmx_dxvk_check";

	/// With -gmx_dxvk on DXVK: each frame Vulkan clears a square on DXVK's own device, a colour that cycles, and it's drawn
	/// in the top left corner. Logs the Vulkan device and what a frame of it costs. Before the game's device is made
	void StartDxvkCheck();
}
