#include "gmx/lua/addon_fixes.h"

#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/log.h"
#include "gmx/lua/chunk_loader.h"

#include <array>

namespace gmx::lua
{
	namespace
	{
		// Wiremod: WireLib.clampPos, behind E2's setPos, propSpawn, holoCreate, holoPos and the rest
		constexpr std::array WireShared{
			SourceEdit{"local minx, miny, minz = -16384, -16384, -16384",
				"local minx, miny, minz = MIN_COORD_FLOAT or -16384, MIN_COORD_FLOAT or -16384, MIN_COORD_FLOAT or -16384"},
			SourceEdit{"local maxx, maxy, maxz = 16384, 16384, 16384",
				"local maxx, maxy, maxz = MAX_COORD_FLOAT or 16384, MAX_COORD_FLOAT or 16384, MAX_COORD_FLOAT or 16384"},
		};

		constexpr std::array WireCameraController{
			SourceEdit{"net.WriteFloat( pos.x )", "net.WriteDouble( pos.x )"},
			SourceEdit{"net.WriteFloat( pos.y )", "net.WriteDouble( pos.y )"},
			SourceEdit{"net.WriteFloat( pos.z )", "net.WriteDouble( pos.z )"},
			SourceEdit{"pos.x = net.ReadFloat()", "pos.x = net.ReadDouble()"},
			SourceEdit{"pos.y = net.ReadFloat()", "pos.y = net.ReadDouble()"},
			SourceEdit{"pos.z = net.ReadFloat()", "pos.z = net.ReadDouble()"},
		};

		constexpr std::array EgpTracker{
			SourceEdit{"net.WriteFloat( self.target_x )", "net.WriteDouble( self.target_x )"},
			SourceEdit{"net.WriteFloat( self.target_y )", "net.WriteDouble( self.target_y )"},
			SourceEdit{"net.WriteFloat( self.target_z )", "net.WriteDouble( self.target_z )"},
			SourceEdit{"tbl.target_x = net.ReadFloat()", "tbl.target_x = net.ReadDouble()"},
			SourceEdit{"tbl.target_y = net.ReadFloat()", "tbl.target_y = net.ReadDouble()"},
			SourceEdit{"tbl.target_z = net.ReadFloat()", "tbl.target_z = net.ReadDouble()"},
		};

		// Starfall: SF.clampPos, behind setPos, prop.create, hologram.create and the rest.
		// Vectors in net.writeTable and bit.tableToString go as doubles under a type of their own (200), so strings
		// saved with float vectors still read back
		constexpr std::array StarfallLib{
			SourceEdit{"math_Clamp(pos[1], -16384, 16384)", "math_Clamp(pos[1], MIN_COORD_FLOAT or -16384, MAX_COORD_FLOAT or 16384)"},
			SourceEdit{"math_Clamp(pos[2], -16384, 16384)", "math_Clamp(pos[2], MIN_COORD_FLOAT or -16384, MAX_COORD_FLOAT or 16384)"},
			SourceEdit{"math_Clamp(pos[3], -16384, 16384)", "math_Clamp(pos[3], MIN_COORD_FLOAT or -16384, MAX_COORD_FLOAT or 16384)"},
			SourceEdit{"ss:writeInt8(TYPE_VECTOR) for i=1, 3 do ss:writeFloat(x[i]) end end",
				"ss:writeInt8(200) for i=1, 3 do ss:writeDouble(x[i]) end end"},
			SourceEdit{"stringtotypefuncs[TYPE_VECTOR] = function() return Vector(ss:readFloat(), ss:readFloat(), ss:readFloat()) end",
				"stringtotypefuncs[TYPE_VECTOR] = function() return Vector(ss:readFloat(), ss:readFloat(), ss:readFloat()) end "
				"stringtotypefuncs[200] = function() return Vector(ss:readDouble(), ss:readDouble(), ss:readDouble()) end"},
		};

		// the clip plane's point is in world space
		constexpr std::array ImprovedClipping{
			SourceEdit{"net.WriteFloat(Pos.x)", "net.WriteDouble(Pos.x)"},
			SourceEdit{"net.WriteFloat(Pos.y)", "net.WriteDouble(Pos.y)"},
			SourceEdit{"net.WriteFloat(Pos.z)", "net.WriteDouble(Pos.z)"},
			SourceEdit{"local Pos = Vector(net.ReadFloat(), net.ReadFloat(), net.ReadFloat())",
				"local Pos = Vector(net.ReadDouble(), net.ReadDouble(), net.ReadDouble())"},
		};

		// The point clicked goes to the owner as floats: written by the tool, read by its panel. Both or neither
		constexpr std::array PrecisionAlignTool{
			SourceEdit{"net.WriteFloat( point.x )", "net.WriteDouble( point.x )"},
			SourceEdit{"net.WriteFloat( point.y )", "net.WriteDouble( point.y )"},
			SourceEdit{"net.WriteFloat( point.z )", "net.WriteDouble( point.z )"},
		};
		constexpr std::array PrecisionAlignPanel{
			SourceEdit{"local point = Vector(net.ReadFloat(), net.ReadFloat(), net.ReadFloat())",
				"local point = Vector(net.ReadDouble(), net.ReadDouble(), net.ReadDouble())"},
		};

		constexpr std::array Fixes{
			AddonFix{"Wiremod", "lua/wire/wireshared.lua", WireShared},
			AddonFix{"Wiremod", "lua/entities/gmod_wire_cameracontroller.lua", WireCameraController},
			AddonFix{"Wiremod", "lua/entities/gmod_wire_egp/lib/objects/3dtracker.lua", EgpTracker},
			AddonFix{"StarfallEx", "lua/starfall/sflib.lua", StarfallLib},
			AddonFix{"Improved Clipping", "lua/weapons/gmod_tool/stools/improved_clipping.lua", ImprovedClipping},
			AddonFix{"Precision Alignment", "lua/weapons/gmod_tool/stools/precision_align.lua", PrecisionAlignTool},
			AddonFix{"Precision Alignment", "lua/weapons/gmod_tool/stools/precision_align/ui.lua", PrecisionAlignPanel},
		};

		std::size_t Count(std::string_view source, std::string_view text)
		{
			std::size_t count = 0;
			for (auto at = source.find(text); at != std::string_view::npos; at = source.find(text, at + text.size()))
				++count;
			return count;
		}

		std::optional<std::string> FixAddons(lua_State*, std::string_view chunk, std::string_view source)
		{
			if (!engine::WideOrigins())
				return std::nullopt;
			for (const auto& fix : Fixes)
			{
				if (!FixesChunk(fix, chunk))
					continue;
				auto fixed = ApplyFix(fix, source);
				if (!fixed)
				{
					Log::Warning("{}: {} isn't a version GMX knows, left as it is", fix.addon, fix.file);
					return std::nullopt;
				}
				Log::Info("{}: {} fixed for GMX's world", fix.addon, fix.file);
				return fixed;
			}
			return std::nullopt;
		}
	}

	std::span<const AddonFix> AddonFixes()
	{
		return Fixes;
	}

	bool FixesChunk(const AddonFix& fix, std::string_view chunk)
	{
		if (!chunk.ends_with(fix.file))
			return false;
		if (chunk.size() == fix.file.size())
			return true;
		auto before = chunk[chunk.size() - fix.file.size() - 1];
		return before == '/' || before == '\\' || before == '@';
	}

	std::optional<std::string> ApplyFix(const AddonFix& fix, std::string_view source)
	{
		std::string fixed(source);
		for (const auto& edit : fix.edits)
		{
			if (Count(fixed, edit.find) != 1)
				return std::nullopt;
			fixed.replace(fixed.find(edit.find), edit.find.size(), edit.replace);
		}
		return fixed;
	}

	std::expected<void, std::string> AddonFixesPatch::Apply(const ModuleImage&)
	{
		AddChunkRewriter(&FixAddons);
		return {};
	}
}
