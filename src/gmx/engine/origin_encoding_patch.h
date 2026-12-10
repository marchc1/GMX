#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>
#include <optional>
#include <string_view>

// Entity origins go to clients as the m_vecOrigin send prop, in Source's coord encoding: clamped to +-16384, and
// from the entity's float anyway. Between GMX peers each axis goes as a raw double instead (wide origins).
// - The engine's DPT_Vector and DPT_Float encoders, decoders, delta compares, zero tests and skips are replaced for
//   position props only, by name, and only while wide: m_vecOrigin, effect data's m_vOrigin[i] and m_vStart, temp
//   entities' points, ragdoll bones. Send table definitions and their CRC stay stock.
// - Temp entities are encoded as they're played, in whatever entity frame the server is in: their floats are
//   relative to it. Outside frames a position Lua kept the double of is sent as that double.
// - The server sends an entity's double where the prop holds its unparented origin, and the prop's floats otherwise,
//   with a bit for whether it's a world position (not relative to a parent).
// - The client narrows world positions into its frame (engine/double_queries.h) and keeps the double it got for
//   each entity.
// - Singleplayer's local network backdoor skips encoding: it copies each prop through its send proxy into its receive
//   proxy (the rows' FastCopy). For a wide prop that copy goes the same way, the double sent and narrowed into the
//   client's frame.
// The packed entity data is shared by every client, so a server is wide for all of them or none: a GMX server that
// turns stock clients away. A client is wide while connected to a GMX server (engine/handshake_patch.h)

namespace gmx::engine
{
	struct SentOrigin
	{
		math::Vector3d value;
		/// Not relative to a parent
		bool world = true;
	};

	/// What goes out for an entity's origin floats, by entity index, if it's an entity's. Set by the server module
	using OriginProvider = std::optional<SentOrigin> (*)(int entityIndex, const math::Vector3f& floats);
	void SetOriginProvider(OriginProvider provider);

	void SetWideOrigins(bool wide);
	bool WideOrigins();

	struct ReceivedOrigin
	{
		/// What the game got: in the client frame, for a world position
		math::Vector3f floats;
		math::Vector3d value;
		bool world = true;
		/// Where in the entity the floats went
		std::ptrdiff_t field = 0;
	};

	/// Client: the last origin a wide server sent for an entity
	std::optional<ReceivedOrigin> LastReceivedOrigin(int entityIndex);
	/// Client: the floats again, for a new client frame
	void RenarrowReceived();
	/// Client: a new level, whose entities and send tables come anew
	void ForgetReceived();

	/// Server: a position Lua or game code has the double of, for the effects and temp entities that send its floats
	/// soon after
	void NoteSentDouble(const math::Vector3d& value);
	/// Server: the double behind a position prop's floats, from the struct it's sent from (a ragdoll's bones)
	using FieldProvider = std::optional<math::Vector3d> (*)(const std::byte* object, std::string_view prop, const math::Vector3f& floats);
	void SetFieldProvider(FieldProvider provider);

	class OriginEncodingPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine wide origins"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
