#include "gmx/lua/lua_calls_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/lua/lua_api.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"

#include <atomic>
#include <format>
#include <optional>
#include <tuple>
#include <vector>

namespace gmx::lua
{
	namespace
	{
		using CallFn = void (*)(lua_State* L, int arguments, int results);
		using PCallFn = int (*)(lua_State* L, int arguments, int results, int handler);

		struct State
		{
			std::vector<Detour> detours;
			CallFn call = nullptr;
			PCallFn pcall = nullptr;
			std::atomic<CallObserver> serverObserver = nullptr;
			std::atomic<CallObserver> clientObserver = nullptr;
			/// The server state's registry, which its coroutines share
			std::atomic<const void*> serverRegistry = nullptr;
			bool dedicated = false;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		const void* RegistryOf(lua_State* L)
		{
			const auto* api = LoadedApi();
			if (!api || !L)
				return nullptr;
			api->pushvalue(L, RegistryIndex);
			const auto* registry = api->topointer(L, -1);
			api->settop(L, -2);
			return registry;
		}

		bool IsServerState(lua_State* L)
		{
			auto& state = Current();
			if (state.dedicated)
				return true;
			auto server = state.serverRegistry.load();
			return server && RegistryOf(L) == server;
		}

		/// The realm the call runs in, and its observer told both ways
		class Observed
		{
		public:
			Observed(lua_State* L, int arguments, int results)
				: L_(L), arguments_(arguments), results_(results)
			{
				bool server = IsServerState(L);
				if (server)
					serverScope_.emplace();
				else
					clientScope_.emplace();
				observer_ = server ? Current().serverObserver.load() : Current().clientObserver.load();
				if (observer_)
					observer_(true, L_, arguments_, results_, 0);
			}
			~Observed()
			{
				if (observer_)
					observer_(false, L_, arguments_, results_, status_);
			}
			Observed(const Observed&) = delete;
			Observed& operator=(const Observed&) = delete;

			int Finished(int status)
			{
				status_ = status;
				return status;
			}

		private:
			std::optional<engine::ServerScope> serverScope_;
			std::optional<engine::ClientScope> clientScope_;
			CallObserver observer_ = nullptr;
			lua_State* L_;
			int arguments_;
			int results_;
			int status_ = 0;
		};

		void CallHook(lua_State* L, int arguments, int results)
		{
			engine::AbsoluteQueries absolute;
			Observed observed(L, arguments, results);
			Current().call(L, arguments, results);
		}

		int PCallHook(lua_State* L, int arguments, int results, int handler)
		{
			engine::AbsoluteQueries absolute;
			Observed observed(L, arguments, results);
			return observed.Finished(Current().pcall(L, arguments, results, handler));
		}
	}

	void SetServerCallObserver(CallObserver observer)
	{
		Current().serverObserver = observer;
	}

	void SetClientCallObserver(CallObserver observer)
	{
		Current().clientObserver = observer;
	}

	void SetServerLuaState(lua_State* L)
	{
		Current().serverRegistry = RegistryOf(L);
	}

	int PCallInFrame(lua_State* L, int arguments, int results)
	{
		if (auto pcall = Current().pcall)
			return pcall(L, arguments, results, 0);
		return LoadedApi()->pcall(L, arguments, results, 0);
	}

	std::expected<void, std::string> LuaCallsPatch::Apply(const ModuleImage& image)
	{
		auto call = platform::FindExport(image, "lua_call");
		auto pcall = platform::FindExport(image, "lua_pcall");
		if (!call || !pcall)
			return std::unexpected(std::format("{} doesn't export lua_call and lua_pcall", image.name));

		auto& state = Current();
		state.dedicated = platform::IsDedicatedServer();
		for (auto [target, hook, original] : {
				 std::tuple{call, reinterpret_cast<void*>(&CallHook), reinterpret_cast<void**>(&state.call)},
				 std::tuple{pcall, reinterpret_cast<void*>(&PCallHook), reinterpret_cast<void**>(&state.pcall)},
			 })
		{
			auto detour = Detour::Create(target, hook);
			if (!detour)
			{
				state.detours.clear();
				return std::unexpected(detour.error());
			}
			*original = detour->Original<void*>();
			state.detours.push_back(std::move(*detour));
		}
		for (auto& detour : state.detours)
		{
			if (auto enabled = detour.Enable(); !enabled)
			{
				state.detours.clear();
				return enabled;
			}
		}
		return {};
	}
}
