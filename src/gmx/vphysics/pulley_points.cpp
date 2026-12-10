#include "gmx/vphysics/pulley_points.h"

#include "gmx/memory/code.h"
#include "gmx/vphysics/pulley_sites.h"

#include <cstddef>
#include <mutex>
#include <unordered_map>

namespace gmx::vphysics
{
	namespace
	{
		struct Registry
		{
			std::mutex mutex;
			std::unordered_map<void*, PulleyPoints> pulleys;
			/// sites::HkConstraintOwner, none where this build's isn't known: then no pulley is kept
			std::optional<std::ptrdiff_t> ownerOffset;
		};

		Registry& Pulleys()
		{
			static Registry registry{.ownerOffset = []() -> std::optional<std::ptrdiff_t> {
				auto offset = sites::HkConstraintOwner.Get();
				return offset ? std::optional(*offset) : std::nullopt;
			}()};
			return registry;
		}

		void* OwnerOf(const Registry& registry, void* constraint)
		{
			return ReadAt<void*>(reinterpret_cast<std::uintptr_t>(constraint) + *registry.ownerOffset);
		}

		void* VTableOf(void* object)
		{
			return ReadAt<void*>(reinterpret_cast<std::uintptr_t>(object));
		}
	}

	void RegisterPulley(void* listed, const PulleyPoints& points)
	{
		auto& registry = Pulleys();
		std::scoped_lock lock(registry.mutex);
		if (registry.ownerOffset)
			registry.pulleys[listed] = points;
	}

	void ForgetPulley(void* listed)
	{
		auto& registry = Pulleys();
		std::scoped_lock lock(registry.mutex);
		registry.pulleys.erase(listed);
	}

	std::optional<PulleyPoints> ListedPulley(void* listed)
	{
		auto& registry = Pulleys();
		std::scoped_lock lock(registry.mutex);
		auto entry = registry.pulleys.find(listed);
		if (entry == registry.pulleys.end())
			return std::nullopt;

		// freed and made again as something else
		const auto& pulley = entry->second;
		if (OwnerOf(registry, listed) != pulley.owner || VTableOf(listed) != pulley.listedVTable || VTableOf(pulley.pulley) != pulley.pulleyVTable)
		{
			registry.pulleys.erase(entry);
			return std::nullopt;
		}
		return entry->second;
	}
}
