#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>
#include <expected>
#include <string>

// New physics objects start at the float position the game passes, through float metres: 16 m steps at 2^33.
// This tells whoever listens about each new object and its game data (the entity), so it can be put where it belongs

namespace gmx::vphysics
{
	struct GamePhysicsObject;

	using ObjectCreatedHandler = void (*)(GamePhysicsObject* object, void* gameData);

	/// One listener. Called inside creation, before the game has the object
	void SetObjectCreatedHandler(ObjectCreatedHandler handler);

	using ObjectDestroyedHandler = void (*)(GamePhysicsObject* object);
	/// One listener. Called as an object is deleted, before anything of it is gone
	void SetObjectDestroyedHandler(ObjectDestroyedHandler handler);

	struct CreationSites
	{
		/// CreatePhysicsObject(env, collide, material, position, angles, params, static), behind CreatePolyObject(Static)
		std::uintptr_t createPolyObject = 0;
		/// CreatePhysicsSphere(env, radius, material, position, angles, params, static)
		std::uintptr_t createSphereObject = 0;

		static std::expected<CreationSites, std::string> Locate(const ModuleImage& image);
	};

	class CreationPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics object creation"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
