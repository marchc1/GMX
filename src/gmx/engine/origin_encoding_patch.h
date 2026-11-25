#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>
#include <optional>

// Entity origins go to clients as the m_vecOrigin send prop, in Source's coord encoding: clamped to +-16384, and
// from the entity's float anyway. Between GMX peers each axis goes as a raw double instead (wide origins).
// - The engine's DPT_Vector encoder, decoder, delta compare, zero test and skip are replaced, for props named
//   m_vecOrigin only and only while wide. Send table definitions and their CRC stay stock.
// - The server sends an entity's double where the prop holds its unparented origin, and the prop's floats otherwise.
// - The client narrows into the game's float as stock does, and keeps the double it got for each entity.
// The packed entity data is shared by every client, so a server is wide for all of them or none: a GMX server that
// turns stock clients away. A client is wide while connected to a GMX server (engine/handshake_patch.h)

namespace gmx::engine
{
	/// The double behind an entity's origin floats, by entity index. Set by the server module
	using OriginProvider = std::optional<math::Vector3d> (*)(int entityIndex, const math::Vector3f& floats);
	void SetOriginProvider(OriginProvider provider);

	void SetWideOrigins(bool wide);
	bool WideOrigins();

	struct ReceivedOrigin
	{
		math::Vector3f floats;
		math::Vector3d value;
	};

	/// Client: the last origin a wide server sent for an entity
	std::optional<ReceivedOrigin> LastReceivedOrigin(int entityIndex);

	class OriginEncodingPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine wide origins"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
