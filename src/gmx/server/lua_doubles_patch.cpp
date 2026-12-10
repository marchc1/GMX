#include "gmx/server/lua_doubles_patch.h"

#include "gmx/activation.h"
#include "gmx/fatal.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/lua/anchored_functions.h"
#include "gmx/lua/gmx_table.h"
#include "gmx/lua/lua_calls_patch.h"
#include "gmx/lua/net_vectors.h"
#include "gmx/lua/precision_tracer.h"
#include "gmx/lua/userdata_patch.h"
#include "gmx/lua/vector_library.h"
#include "gmx/memory/code.h"
#include "gmx/platform/process.h"
#include "gmx/server/lua_entity_functions.h"
#include "gmx/server/lua_frame_functions.h"
#include "gmx/server/lua_matrix_functions.h"
#include "gmx/server/lua_stored_vectors.h"
#include "gmx/server/lua_query_functions.h"
#include "gmx/server/server_binary.h"

#include <format>
#include <optional>

namespace gmx::server
{
	namespace
	{
		using InitLuaClassesFn = void (*)(void* luaInterface);

		struct State
		{
			std::uintptr_t luaInterfaceGlobal = 0;
			std::optional<Detour> detour;
			InitLuaClassesFn original = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		std::expected<void, std::string> Install()
		{
			auto api = lua::LoadedApi();
			if (!api)
				return std::unexpected("lua_shared.dll's API isn't loaded");

			auto luaInterface = ReadAt<void*>(Current().luaInterfaceGlobal);
			auto L = lua::StateOf(luaInterface);
			if (!L)
				return std::unexpected("no server lua_State");
			lua::SetServerLuaState(L);

			if (auto vectors = lua::InstallVectorLibrary(*api, L); !vectors)
				return std::unexpected(std::format("Vector: {}", vectors.error()));
			lua::InstallGmxTable(*api, L);
			if (auto entities = InstallEntityFunctions(*api, L); !entities)
				return std::unexpected(std::format("entity functions: {}", entities.error()));
			if (auto queries = InstallQueryFunctions(*api, L); !queries)
				return std::unexpected(std::format("query functions: {}", queries.error()));
			if (auto framed = InstallFramedFunctions(*api, L); !framed)
				Log::Warning("lua: not wrapped: {}", framed.error());
			if (auto matrices = InstallMatrixFunctions(*api, L); !matrices)
				Log::Warning("lua: not wrapped: {}", matrices.error());
			if (auto stored = InstallStoredVectors(*api, L); !stored)
				Log::Warning("lua: not wrapped: {}", stored.error());
			if (auto anchored = lua::InstallAnchoredFunctions(*api, L, lua::SharedAnchoredFunctions()); !anchored)
				Log::Warning("lua: not wrapped: {}", anchored.error());
			if (auto world = InstallWorldChecks(*api, L); !world)
				Log::Warning("lua: not wrapped: {}", world.error());
			if (engine::WideOrigins())
			{
				if (auto net = lua::InstallWideNetVectors(*api, L); !net)
					Log::Warning("lua: not wrapped: {}", net.error());
			}

			if (platform::HasLaunchOption(lua::TraceLuaOption))
			{
				auto own = platform::ModuleContaining(reinterpret_cast<const void*>(&Install));
				auto traced = lua::InstallPrecisionTracer(*api, L, own ? own->code : std::span<const std::byte>{});
				if (!traced)
					return std::unexpected(std::format("precision tracer: {}", traced.error()));
				Log::Info("lua precision: tracing {} C functions", *traced);
			}
			return {};
		}

		void InitLuaClassesHook(void* luaInterface)
		{
			Current().original(luaInterface);

			// Lua would run on float vectors without saying so
			if (auto installed = Install(); !installed)
			{
				auto why = std::format("server lua doubles: {}", installed.error());
				if (platform::IsDedicatedServer())
					Fatal(why);
				// the game's level goes on as it is; the next one stays stock
				SetServerHalfUnavailable(why);
				return;
			}
			Log::Info("lua: double Vector and entity positions installed");
		}
	}

	std::expected<void, std::string> LuaDoublesPatch::Apply(const ModuleImage& image)
	{
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(binary->initLuaClasses), reinterpret_cast<void*>(&InitLuaClassesHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Current();
		state.luaInterfaceGlobal = binary->luaInterfaceGlobal;
		state.original = detour->Original<InitLuaClassesFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		// a stock level's server Lua is just Lua; its state may go to the next level's client
		OnGmxSwitch([](bool on) {
			if (!on)
				lua::SetServerLuaState(nullptr);
		});
		return {};
	}
}
