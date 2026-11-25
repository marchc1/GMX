#include "gmx/vphysics/pulley_points.h"

#include "gmx/memory/code.h"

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
		};

		Registry& Pulleys()
		{
			static Registry registry;
			return registry;
		}

		void* OwnerOf(void* constraint)
		{
			return ReadAt<void*>(reinterpret_cast<std::uintptr_t>(constraint) + ConstraintOwnerOffset);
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
		if (OwnerOf(listed) != pulley.owner || VTableOf(listed) != pulley.listedVTable || VTableOf(pulley.pulley) != pulley.pulleyVTable)
		{
			registry.pulleys.erase(entry);
			return std::nullopt;
		}
		return entry->second;
	}
}
