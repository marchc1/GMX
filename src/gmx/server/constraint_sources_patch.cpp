#include "gmx/server/constraint_sources_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/constraint_patch.h"

#include <array>
#include <cstring>
#include <format>
#include <span>

namespace gmx::server
{
	namespace
	{
		// after CBaseEntity's 245 slots and CPhysConstraint's two
		constexpr int CreateConstraintSlot = 247;
		constexpr int ActivateSlot = 33;

		struct Expected
		{
			const char* className;
			int slot;
			/// IPhysicsEnvironment slot the function has to call
			std::int32_t environmentCall;
		};

		// IPhysicsEnvironment slots, MSVC order: the symbolled Linux vphysics less its second destructor
		constexpr Expected Classes[] = {
			{"CPhysFixed", CreateConstraintSlot, 0x88},
			{"CPhysBallSocket", CreateConstraintSlot, 0x98},
			{"CPhysHinge", CreateConstraintSlot, 0x80},
			{"CPhysLength", CreateConstraintSlot, 0xA8},
			{"CPhysSlideConstraint", CreateConstraintSlot, 0x90},
			{"CRagdollConstraint", CreateConstraintSlot, 0x78},
			{"CPhysPulley", CreateConstraintSlot, 0xA0},
			{"CPhysicsSpring", ActivateSlot, 0x68},
		};
		constexpr std::size_t ClassCount = std::size(Classes);
		constexpr std::size_t FunctionReach = 0x600;

		using CreateConstraintFn = void* (*)(std::byte* self, void* group, const void* info);
		using ActivateFn = void (*)(std::byte* self);

		struct State
		{
			std::vector<Detour> detours;
			std::array<void*, ClassCount> originals{};
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// The constraint entities being activated on this thread, innermost last
		thread_local std::vector<std::byte*> activating;

		struct Activating
		{
			explicit Activating(std::byte* entity) { activating.push_back(entity); }
			~Activating() { activating.pop_back(); }
			Activating(const Activating&) = delete;
			Activating& operator=(const Activating&) = delete;
		};

		std::optional<vphysics::ConstraintSource> CurrentSource()
		{
			auto entities = TrackedEntities();
			if (activating.empty() || !entities)
				return std::nullopt;

			auto entity = activating.back();
			if (!entities->Origins().Tracks(entities->AbsOrigin(entity)))
				return std::nullopt;

			vphysics::ConstraintSource source{.frame = entities->ToWorld(entity)};
			if (auto keyValues = entities->KeyValuesOf(entity))
			{
				source.attachPoint = keyValues->Vector("attachpoint");
				source.hingeAxis = keyValues->Vector("hingeaxis");
				source.slideAxis = keyValues->Vector("slideaxis");
				source.springAxis = keyValues->Vector("springaxis");
				source.length = keyValues->Number("length");
				source.position2 = keyValues->Vector("position2");
				source.addLength = keyValues->Number("addlength");
				source.gearRatio = keyValues->Number("gearratio");
			}
			return source;
		}

		template <std::size_t index>
		void* CreateConstraintHook(std::byte* self, void* group, const void* info)
		{
			Activating scope(self);
			return reinterpret_cast<CreateConstraintFn>(Current().originals[index])(self, group, info);
		}

		template <std::size_t index>
		void ActivateHook(std::byte* self)
		{
			Activating scope(self);
			reinterpret_cast<ActivateFn>(Current().originals[index])(self);
		}

		template <std::size_t index>
		void* HookFor()
		{
			if (Classes[index].slot == ActivateSlot)
				return reinterpret_cast<void*>(&ActivateHook<index>);
			return reinterpret_cast<void*>(&CreateConstraintHook<index>);
		}

		template <std::size_t... indices>
		std::array<void*, ClassCount> Hooks(std::index_sequence<indices...>)
		{
			return {HookFor<indices>()...};
		}

		/// call [rax/rcx/rdx + slot], either encoding
		bool CallsSlot(std::uintptr_t function, std::int32_t slot)
		{
			for (std::size_t at = 0; at + 6 <= FunctionReach; ++at)
			{
				auto opcode = ReadAt<std::uint8_t>(function + at);
				auto modrm = ReadAt<std::uint8_t>(function + at + 1);
				if (opcode != 0xFF)
					continue;
				if ((modrm & 0xF8) == 0x90 && ReadAt<std::int32_t>(function + at + 2) == slot)
					return true;
				if (slot < 0x80 && (modrm & 0xF8) == 0x50 && ReadAt<std::uint8_t>(function + at + 2) == slot)
					return true;
			}
			return false;
		}
	}

	std::expected<ConstraintSourceSites, std::string> ConstraintSourceSites::Locate(const ModuleImage& image)
	{
		ConstraintSourceSites sites;
		for (const auto& expected : Classes)
		{
			auto vtable = platform::FindVTable(image, expected.className);
			if (!vtable)
				return std::unexpected(vtable.error());

			auto function = (*vtable)[expected.slot];
			if (!CallsSlot(function, expected.environmentCall))
				return std::unexpected(std::format("{} slot {} doesn't create its constraint as expected", expected.className, expected.slot));
			sites.entries.push_back({expected.className, function});
		}
		return sites;
	}

	std::expected<void, std::string> ConstraintSourcesPatch::Apply(const ModuleImage& image)
	{
		auto sites = ConstraintSourceSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto& state = Current();
		auto hooks = Hooks(std::make_index_sequence<ClassCount>{});
		for (std::size_t i = 0; i < ClassCount; ++i)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(sites->entries[i].function), hooks[i]);
			if (!detour)
			{
				state.detours.clear();
				return std::unexpected(std::format("{}: {}", sites->entries[i].className, detour.error()));
			}
			state.originals[i] = detour->Original<void*>();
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

		vphysics::SetConstraintSourceProvider(&CurrentSource);
		return {};
	}
}
