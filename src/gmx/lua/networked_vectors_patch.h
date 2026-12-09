#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>
#include <expected>
#include <string>

// SetNWVector and SetGlobalVector go to clients in the "NetworkedVar" user message, in Source's coord encoding: the
// integer part wraps at 16384. Between GMX peers (while origins are wide, engine/origin_encoding_patch.h) a vector
// goes as three doubles instead: the server sends the Vector's doubles while its floats are still them, and the
// client's Vector gets them back

namespace gmx::lua
{
	struct NetworkedVarServerSites
	{
		/// Sends one networked var to a filter: entity, type, name, value
		std::uintptr_t send = 0;
		/// WRITE_VEC3COORD(const Vector&)
		std::uintptr_t writeVector = 0;
		/// The user message's bf_write*
		std::uintptr_t messageBuffer = 0;

		static std::expected<NetworkedVarServerSites, std::string> Locate(const ModuleImage& image);
	};

	struct NetworkedVarClientSites
	{
		/// The "NetworkedVar" user message handler
		std::uintptr_t handler = 0;
		/// bf_read::ReadBitVec3Coord, called by its Vector case
		std::uintptr_t readVector = 0;
		/// Pushes the Vector it read
		std::uintptr_t pushVector = 0;

		static std::expected<NetworkedVarClientSites, std::string> Locate(const ModuleImage& image);
	};

	class NetworkedVectorsServerPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server networked vectors"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};

	class NetworkedVectorsClientPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client networked vectors"; }
		std::string_view Module() const override { return "client.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
