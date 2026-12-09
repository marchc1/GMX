#include "gmx/patches.h"

#include "gmx/client/bone_setup_patch.h"
#include "gmx/client/client_frame_patch.h"
#include "gmx/client/client_lua_patch.h"
#include "gmx/client/model_lighting_patch.h"
#include "gmx/client/far_plane_patch.h"
#include "gmx/client/frame_step_shift.h"
#include "gmx/client/showpos_patch.h"
#include "gmx/client/world_effects_patch.h"
#include "gmx/engine/client_view_patch.h"
#include "gmx/engine/handshake_patch.h"
#include "gmx/engine/level_switch_patch.h"
#include "gmx/engine/map_files_patch.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/engine/pvs_patch.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/lua/addon_fixes.h"
#include "gmx/lua/chunk_loader.h"
#include "gmx/lua/coordinate_enums_patch.h"
#include "gmx/lua/lua_calls_patch.h"
#include "gmx/lua/menu_status_patch.h"
#include "gmx/lua/networked_vectors_patch.h"
#include "gmx/lua/userdata_patch.h"
#include "gmx/platform/background_window.h"
#include "gmx/platform/d3d9_device_patch.h"
#include "gmx/platform/process.h"
#include "gmx/server/collision_property_patch.h"
#include "gmx/server/constraint_sources_patch.h"
#include "gmx/server/coord_limit_patch.h"
#include "gmx/server/entities_patch.h"
#include "gmx/server/lua_doubles_patch.h"
#include "gmx/server/movement_patch.h"
#include "gmx/server/player_physics_patch.h"
#include "gmx/server/simulation_patch.h"
#include "gmx/server/transmit_patch.h"
#include "gmx/server/weapons_patch.h"
#include "gmx/server/explosions_patch.h"
#include "gmx/vphysics/broadphase_patch.h"
#include "gmx/vphysics/constraint_patch.h"
#include "gmx/vphysics/constraint_solver_patch.h"
#include "gmx/vphysics/contact_point_patch.h"
#include "gmx/vphysics/creation_patch.h"
#include "gmx/vphysics/position_patch.h"
#include "gmx/vphysics/shadow_patch.h"
#include "gmx/vphysics/hull_patch.h"
#include "gmx/vphysics/impact_patch.h"
#include "gmx/vphysics/mindist_patch.h"
#include "gmx/vphysics/polysoup_patch.h"
#include "gmx/vphysics/sleep_patch.h"
#include "gmx/vphysics/vehicle_patch.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <memory>

namespace gmx
{
	void AddPatches(PatchRegistry& registry, Host host)
	{
		registry.Add(std::make_unique<engine::MapFilesPatch>());
		registry.Add(std::make_unique<lua::ChunkLoaderPatch>());
		registry.Add(std::make_unique<lua::AddonFixesPatch>());
		registry.Add(std::make_unique<vphysics::PolysoupPatch>());
		if (host == Host::Client)
		{
			registry.Add(std::make_unique<engine::HandshakePatch>());
			registry.Add(std::make_unique<engine::OriginEncodingPatch>());
			// before the trace patch, which hooks what this one checks
			registry.Add(std::make_unique<engine::ClientViewPatch>());
			registry.Add(std::make_unique<engine::TracePatch>(true));
			registry.Add(std::make_unique<client::ModelLightingPatch>());
			registry.Add(std::make_unique<client::ClientFramePatch>());
			registry.Add(std::make_unique<client::ClientShiftPatch>());
			registry.Add(std::make_unique<client::EngineShiftPatch>());
			registry.Add(std::make_unique<client::BoneSetupPatch>());
			registry.Add(std::make_unique<client::ShowPosPatch>());
			registry.Add(std::make_unique<client::FarPlanePatch>());
			registry.Add(std::make_unique<client::WorldEffectsPatch>());
			registry.Add(std::make_unique<client::ClientLuaPatch>());
			registry.Add(std::make_unique<lua::UserdataPatch>());
			registry.Add(std::make_unique<lua::LuaCallsPatch>());
			registry.Add(std::make_unique<lua::CoordinateEnumsPatch>(true));
			registry.Add(std::make_unique<lua::MenuStatusPatch>());
			registry.Add(std::make_unique<lua::NetworkedVectorsClientPatch>());
			registry.Add(std::make_unique<platform::D3D9DevicePatch>(platform::HasLaunchOption(platform::BackgroundOption)));
			return;
		}

		registry.Add(std::make_unique<engine::LevelSwitchPatch>());
		registry.Add(std::make_unique<vphysics::DoubleInterfacePatch>());
		registry.Add(std::make_unique<vphysics::FastImpactPatch>());
		registry.Add(std::make_unique<vphysics::HullPrecisionPatch>());
		registry.Add(std::make_unique<vphysics::SleepPrecisionPatch>());
		registry.Add(std::make_unique<vphysics::CreationPatch>());
		registry.Add(std::make_unique<vphysics::ConstraintPatch>());
		registry.Add(std::make_unique<vphysics::ConstraintSolverPatch>());
		registry.Add(std::make_unique<vphysics::MindistPrecisionPatch>());
		registry.Add(std::make_unique<vphysics::BroadphasePatch>());
		registry.Add(std::make_unique<vphysics::VehiclePatch>());
		registry.Add(std::make_unique<vphysics::PositionPatch>());
		registry.Add(std::make_unique<vphysics::ContactPointPatch>());
		registry.Add(std::make_unique<vphysics::ShadowPatch>());
		registry.Add(std::make_unique<engine::PartitionPatch>());
		registry.Add(std::make_unique<engine::TracePatch>());
		registry.Add(std::make_unique<engine::PvsPatch>());
		registry.Add(std::make_unique<engine::HandshakePatch>());
		registry.Add(std::make_unique<engine::OriginEncodingPatch>());
		registry.Add(std::make_unique<server::CoordLimitPatch>());
		registry.Add(std::make_unique<server::EntitiesPatch>());
		registry.Add(std::make_unique<server::LuaDoublesPatch>());
		registry.Add(std::make_unique<server::ConstraintSourcesPatch>());
		registry.Add(std::make_unique<server::CollisionPropertyPatch>());
		registry.Add(std::make_unique<server::MovementPatch>());
		registry.Add(std::make_unique<server::PlayerPhysicsPatch>());
		registry.Add(std::make_unique<server::WeaponsPatch>());
		registry.Add(std::make_unique<server::ExplosionsPatch>());
		registry.Add(std::make_unique<server::SimulationPatch>());
		registry.Add(std::make_unique<server::TransmitPatch>());
		registry.Add(std::make_unique<lua::UserdataPatch>());
		registry.Add(std::make_unique<lua::LuaCallsPatch>());
		registry.Add(std::make_unique<lua::CoordinateEnumsPatch>(false));
		registry.Add(std::make_unique<lua::NetworkedVectorsServerPatch>());
	}
}
