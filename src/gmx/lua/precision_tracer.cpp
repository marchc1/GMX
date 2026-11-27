#include "gmx/lua/precision_tracer.h"

#include "gmx/log.h"
#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <set>
#include <string_view>

namespace gmx::lua
{
	namespace
	{
		constexpr int Original = UpvalueIndex(1);
		constexpr int Id = UpvalueIndex(2);

		using Clock = std::chrono::steady_clock;
		constexpr auto ReportInterval = std::chrono::seconds(5);
		constexpr std::size_t ReportLines = 20;

		// stack-sensitive or yielding: wrapping them in lua_call changes what they do
		constexpr std::string_view SkippedTables[] = {"_G", "coroutine", "debug", "io", "jit", "math", "os", "package",
			"string", "table", "bit", "ffi"};
		constexpr std::string_view SkippedGlobals[] = {"assert", "collectgarbage", "dofile", "error", "gcinfo", "getfenv",
			"getmetatable", "ipairs", "load", "loadfile", "loadstring", "module", "newproxy", "next", "pairs", "pcall",
			"print", "rawequal", "rawget", "rawlen", "rawset", "require", "select", "setfenv", "setmetatable", "tonumber",
			"tostring", "type", "unpack", "xpcall"};

		struct Counter
		{
			std::string function;
			std::size_t in = 0;
			std::size_t out = 0;
		};

		struct State
		{
			const Api* api = nullptr;
			std::vector<Counter> counters;
			std::size_t calls = 0;
			Clock::time_point nextReport{};
			std::size_t reported = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		bool Far(const math::Vector3f& v)
		{
			return std::abs(v.x) >= FarComponent || std::abs(v.y) >= FarComponent || std::abs(v.z) >= FarComponent;
		}

		/// A Vector worth more than its floats
		bool CarriesPrecision(const Api& api, lua_State* L, int index)
		{
			auto vector = VectorRef::At(api, L, index);
			return vector && vector->DoublesValid() && vector->Get() != mirror::Widen(vector->Floats());
		}

		bool FarFloatsOnly(const Api& api, lua_State* L, int index)
		{
			auto vector = VectorRef::At(api, L, index);
			return vector && !vector->DoublesValid() && Far(vector->Floats());
		}

		/// The value, or a table of values one level down, like a trace result
		bool LosesOnTheWayOut(const Api& api, lua_State* L, int index)
		{
			if (FarFloatsOnly(api, L, index))
				return true;
			if (api.type(L, index) != Table)
				return false;

			bool loses = false;
			api.pushnil(L);
			while (api.next(L, index))
			{
				loses = loses || FarFloatsOnly(api, L, -1);
				api.settop(L, -2);
			}
			return loses;
		}

		void ReportIfDue(State& state)
		{
			if (++state.calls % 256 != 0)
				return;
			auto now = Clock::now();
			if (now < state.nextReport)
				return;
			state.nextReport = now + ReportInterval;

			std::size_t total = 0;
			for (const auto& counter : state.counters)
				total += counter.in + counter.out;
			if (total == state.reported)
				return;
			state.reported = total;

			Log::Info("lua precision: {} losses", total);
			for (const auto& loss : PrecisionLosses(ReportLines))
				Log::Info("lua precision:   {} in {} out {}", loss.function, loss.in, loss.out);
		}

		int Traced(lua_State* L)
		{
			auto& state = Current();
			const auto& api = *state.api;
			auto& counter = state.counters[static_cast<std::size_t>(api.tonumber(L, Id))];

			int arguments = api.gettop(L);
			for (int i = 1; i <= arguments; ++i)
			{
				if (CarriesPrecision(api, L, i))
				{
					++counter.in;
					break;
				}
			}

			api.pushvalue(L, Original);
			api.insert(L, 1);
			api.call(L, arguments, MultipleReturns);

			int results = api.gettop(L);
			for (int i = 1; i <= results; ++i)
			{
				if (LosesOnTheWayOut(api, L, i))
				{
					++counter.out;
					break;
				}
			}

			ReportIfDue(state);
			return results;
		}

		bool InCode(std::span<const std::byte> code, CFunction function)
		{
			auto address = reinterpret_cast<const std::byte*>(function);
			return address >= code.data() && address < code.data() + code.size();
		}

		/// Wraps the C functions of the table at index, names prefix + key
		void WrapTable(State& state, lua_State* L, int table, const std::string& prefix, std::span<const std::byte> ownCode,
			bool globals, std::size_t& wrapped)
		{
			const auto& api = *state.api;

			// collected first: changing values while next() walks a table is fine, but keep it simple
			std::vector<std::string> keys;
			api.pushnil(L);
			while (api.next(L, table))
			{
				if (api.type(L, -2) == String && api.iscfunction(L, -1) && !InCode(ownCode, api.tocfunction(L, -1)))
					keys.emplace_back(api.tolstring(L, -2, nullptr));
				api.settop(L, -2);
			}

			for (const auto& key : keys)
			{
				if (key == "__gc")
					continue;
				if (globals && std::ranges::find(SkippedGlobals, key) != std::end(SkippedGlobals))
					continue;

				state.counters.push_back({.function = prefix + key});
				api.pushstring(L, key.c_str());
				api.pushstring(L, key.c_str());
				api.rawget(L, table);
				api.pushnumber(L, static_cast<double>(state.counters.size() - 1));
				api.pushcclosure(L, &Traced, 2);
				api.rawset(L, table);
				++wrapped;
			}
		}
	}

	std::expected<std::size_t, std::string> InstallPrecisionTracer(const Api& api, lua_State* L, std::span<const std::byte> ownCode)
	{
		auto& state = Current();
		state.api = &api;
		state.nextReport = Clock::now() + ReportInterval;

		int top = api.gettop(L);
		std::size_t wrapped = 0;
		std::set<const void*> seen;

		// metatables: registry tables with a MetaName
		api.pushnil(L);
		while (api.next(L, RegistryIndex))
		{
			int value = api.gettop(L);
			if (api.type(L, value) == Table && seen.insert(api.topointer(L, value)).second)
			{
				api.pushstring(L, "MetaName");
				api.rawget(L, value);
				if (api.type(L, -1) == String)
				{
					std::string name = api.tolstring(L, -1, nullptr);
					api.settop(L, value);
					WrapTable(state, L, value, name + ":", ownCode, false, wrapped);
				}
			}
			api.settop(L, value - 1);
		}

		// libraries and plain global functions
		api.pushvalue(L, GlobalsIndex);
		int globals = api.gettop(L);
		seen.insert(api.topointer(L, globals));

		std::vector<std::string> libraries;
		api.pushnil(L);
		while (api.next(L, globals))
		{
			if (api.type(L, -2) == String && api.type(L, -1) == Table)
			{
				std::string name = api.tolstring(L, -2, nullptr);
				if (std::ranges::find(SkippedTables, name) == std::end(SkippedTables))
					libraries.push_back(name);
			}
			api.settop(L, -2);
		}

		for (const auto& name : libraries)
		{
			api.getfield(L, globals, name.c_str());
			int library = api.gettop(L);
			if (seen.insert(api.topointer(L, library)).second)
				WrapTable(state, L, library, name + ".", ownCode, false, wrapped);
			api.settop(L, globals);
		}

		WrapTable(state, L, globals, "", ownCode, true, wrapped);
		api.settop(L, top);
		return wrapped;
	}

	std::vector<PrecisionLoss> PrecisionLosses(std::size_t limit)
	{
		std::vector<PrecisionLoss> losses;
		for (const auto& counter : Current().counters)
		{
			if (counter.in + counter.out > 0)
				losses.push_back({counter.function, counter.in, counter.out});
		}
		std::ranges::sort(losses, [](const auto& a, const auto& b) { return a.in + a.out > b.in + b.out; });
		if (losses.size() > limit)
			losses.resize(limit);
		return losses;
	}
}
