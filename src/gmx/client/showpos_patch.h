#pragma once

#include "gmx/patching/patch.h"

// cl_showpos prints the local player's origin as the client has it: relative to the client frame
// (client/client_frame_patch.h). Its line is drawn with the world position instead, as GarrysModLargeMaps did

namespace gmx::client
{
	class ShowPosPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client cl_showpos"; }
		std::string_view Module() const override { return "vguimatsurface.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
