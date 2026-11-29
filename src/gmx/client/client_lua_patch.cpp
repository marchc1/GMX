#include "gmx/client/client_lua_patch.h"

#include "gmx/client/bone_setup_patch.h"
#include "gmx/client/client_binary.h"
#include "gmx/client/client_frame_patch.h"
#include "gmx/client/effect_data.h"
#include "gmx/client/far_entities.h"
#include "gmx/client/ground_renderer.h"
#include "gmx/client/render_space.h"
#include "gmx/client/world_objects.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/lua/anchored_functions.h"
#include "gmx/lua/lua_calls_patch.h"
#include "gmx/lua/matrix_library.h"
#include "gmx/lua/net_vectors.h"
#include "gmx/lua/userdata.h"
#include "gmx/lua/userdata_patch.h"
#include "gmx/lua/vector_library.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/lua_wrapping.h"

#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gmx::client
{
	namespace
	{
		namespace wrapping = server::wrapping;

		/// When a function's positions are world positions
		enum class Space
		{
			Always,
			/// Drawn with: in a 3D view with no model matrix (client/render_space.h)
			Drawn,
			/// In a 3D view
			View3D,
			/// The model matrix, in a 3D view, when there is one
			Model,
		};

		/// Which of a function's arguments and results are positions (bit i is index i + 1), and the position fields
		/// of a table given as its first argument or got back as its first result
		struct Spec
		{
			Space space = Space::Always;
			std::uint8_t arguments = 0;
			std::uint8_t results = 0;
			std::array<const char*, 2> argumentFields{};
			std::array<const char*, 3> resultFields{};
			/// VMatrix arguments and results whose translation is a position
			std::uint8_t matrixArguments = 0;
			std::uint8_t matrixResults = 0;
			/// The matrix arguments are relative when this argument is true (cam.PushModelMatrix's multiply)
			int relativeWhen = 0;
		};

		constexpr std::uint8_t At(int index)
		{
			return static_cast<std::uint8_t>(1u << (index - 1));
		}

		constexpr Spec Takes(std::uint8_t arguments) { return {.arguments = arguments}; }
		constexpr Spec Gives(std::uint8_t results) { return {.results = results}; }

		constexpr Spec Trace{.argumentFields = {"start", "endpos"}, .resultFields = {"HitPos", "StartPos"}};
		/// cam.Start3D and the like are Lua, over cam.Start
		constexpr Spec View{.argumentFields = {"origin"}};
		constexpr Spec Attachment{.resultFields = {"Pos"}};
		constexpr Spec TakesMatrix(std::uint8_t arguments) { return {.matrixArguments = arguments}; }
		constexpr Spec Draws(std::uint8_t arguments) { return {.space = Space::Drawn, .arguments = arguments}; }

		struct Wrapped
		{
			const char* table;
			const char* field;
			Spec spec;
		};

		/// Metatables
		constexpr Wrapped Methods[] = {
			{"Entity", "SetPos", Takes(At(2))},
			{"Entity", "SetNetworkOrigin", Takes(At(2))},
			{"Entity", "GetSurroundingBounds", Gives(At(1) | At(2))},
			{"Entity", "GetAttachment", Attachment},
			{"Entity", "SetBoneMatrix", TakesMatrix(At(3))},
			{"Entity", "SetBonePosition", Takes(At(3))},
			{"Entity", "SetRenderBoundsWS", Takes(At(2) | At(3))},
			{"Player", "GetShootPos", Gives(At(1))},
			{"PhysObj", "GetPos", Gives(At(1))},
			{"PhysObj", "SetPos", Takes(At(2))},
			{"PhysObj", "LocalToWorld", Gives(At(1))},
			{"PhysObj", "WorldToLocal", Takes(At(2))},
			{"PhysObj", "ApplyForceOffset", Takes(At(3))},
			{"PhysObj", "CalculateForceOffset", Takes(At(3))},
			{"PhysObj", "GetVelocityAtPoint", Takes(At(2))},
			{"Vector", "ToScreen", Takes(At(1))},
			{"CLuaEmitter", "Add", Takes(At(3))},
			{"CLuaEmitter", "SetPos", Takes(At(2))},
			{"CLuaEmitter", "GetPos", Gives(At(1))},
			{"CLuaParticle", "SetPos", Takes(At(2))},
			{"CLuaParticle", "GetPos", Gives(At(1))},
			{"CNewParticleEffect", "SetSortOrigin", Takes(At(2))},
			{"ProjectedTexture", "SetPos", Takes(At(2))},
			{"ProjectedTexture", "GetPos", Gives(At(1))},
		};

		/// Libraries, then globals (no table)
		constexpr Wrapped Functions[] = {
			{"util", "TraceLine", Trace},
			{"util", "TraceHull", Trace},
			{"util", "TraceEntity", Trace},
			{"util", "PointContents", Takes(At(1))},
			{"util", "Decal", Takes(At(2) | At(3))},
			{"util", "DecalEx", Takes(At(3))},
			{"render", "DrawLine", Draws(At(1) | At(2))},
			{"render", "DrawBox", Draws(At(1))},
			{"render", "DrawWireframeBox", Draws(At(1))},
			{"render", "DrawSphere", Draws(At(1))},
			{"render", "DrawWireframeSphere", Draws(At(1))},
			{"render", "DrawBeam", Draws(At(1) | At(2))},
			{"render", "AddBeam", Draws(At(1))},
			{"render", "DrawSprite", Draws(At(1))},
			{"render", "DrawQuad", Draws(At(1) | At(2) | At(3) | At(4))},
			{"render", "DrawQuadEasy", Draws(At(1))},
			{"render", "SetLightingOrigin", Takes(At(1))},
			{"render", "ComputeLighting", Takes(At(1))},
			{"render", "ComputeDynamicLighting", Takes(At(1))},
			{"render", "GetLightColor", Takes(At(1))},
			{"render", "ComputePixelDiameterOfSphere", Takes(At(1))},
			{"debugoverlay", "Axis", Takes(At(1))},
			{"debugoverlay", "Box", Takes(At(1))},
			{"debugoverlay", "BoxAngles", Takes(At(1))},
			{"debugoverlay", "Cross", Takes(At(1))},
			{"debugoverlay", "EntityTextAtPosition", Takes(At(1))},
			{"debugoverlay", "Grid", Takes(At(1))},
			{"debugoverlay", "Line", Takes(At(1) | At(2))},
			{"debugoverlay", "Sphere", Takes(At(1))},
			{"debugoverlay", "SweptBox", Takes(At(1) | At(2))},
			{"debugoverlay", "Text", Takes(At(1))},
			{"debugoverlay", "Triangle", Takes(At(1) | At(2) | At(3))},
			{"effects", "BeamRingPoint", Takes(At(1))},
			{"effects", "BubbleTrail", Takes(At(1) | At(2))},
			// a world box to fill
			{"effects", "Bubbles", Takes(At(1) | At(2))},
			{"effects", "TracerSound", Takes(At(1) | At(2))},
			{"cam", "Start", View},
			{"cam", "Start3D2D", {.space = Space::View3D, .arguments = At(1)}},
			{"cam", "PushModelMatrix", {.space = Space::View3D, .matrixArguments = At(1), .relativeWhen = 2}},
			{"cam", "GetModelMatrix", {.space = Space::Model, .matrixResults = At(1)}},
			{"render", "RenderView", View},
			{"ents", "FindInSphere", Takes(At(1))},
			{"ents", "FindInBox", Takes(At(1) | At(2))},
			{"ents", "FindInCone", Takes(At(1))},
			{"ents", "FindAlongRay", Takes(At(1) | At(2))},
			{"sound", "Play", Takes(At(2))},
			{"util", "ParticleTracer", Takes(At(2) | At(3))},
			{"util", "ParticleTracerEx", Takes(At(2) | At(3))},
			{nullptr, "ParticleEffect", Takes(At(2))},
			{nullptr, "EyePos", Gives(At(1))},
			{nullptr, "MainEyePos", Gives(At(1))},
			{nullptr, "ParticleEmitter", Takes(At(1))},
			{nullptr, "EmitSound", Takes(At(2))},
		};

		/// Hooks C++ runs with positions: which of their arguments are, a table argument with an origin, and whether
		/// the table they give back has one
		struct HookSpec
		{
			std::string_view name;
			std::uint8_t arguments = 0;
			int tableArgument = 0;
			/// The table it gives back has an origin
			bool resultOrigin = false;
			/// The first thing it gives back is a position
			bool resultPosition = false;
		};

		constexpr HookSpec Hooks[] = {
			{"CalcView", At(2), 0, true},
			{"CalcVehicleView", 0, 3, true},
			{"RenderScene", At(1), 0, false},
			{"PlayerFootstep", At(2), 0, false},
			{"DrawPhysgunBeam", At(6), 0, false},
			{"CalcViewModelView", At(3) | At(5), 0, false, true},
		};

		/// ENT:CalcAbsolutePosition(pos, ang), called by C++ on the entity itself. ACF's scalable entities return GetPos()
		constexpr HookSpec EntityPosition{"CalcAbsolutePosition", At(2), 0, false, true};

		struct State
		{
			ClientBinary binary;
			std::optional<Detour> detour;
			using InitLuaClassesFn = void (*)(void* luaInterface);
			InitLuaClassesFn original = nullptr;
			std::atomic<lua::lua_State*> client = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// The frame, when it's away from the origin
		std::optional<math::Vector3d> Moved()
		{
			auto frame = engine::ClientFrame();
			if (!frame || (frame->x == 0.0 && frame->y == 0.0 && frame->z == 0.0))
				return std::nullopt;
			return frame;
		}

		/// Where the first argument's floats are measured from: the frame, or its own origin while its bones are set up
		std::optional<math::Vector3d> FrameOf(const lua::Api& api, lua::lua_State* L)
		{
			if (Placing())
			{
				if (auto handle = lua::EntityHandleAt(api, L, 1))
				{
					if (auto origin = PlacedOrigin(*handle))
						return origin;
				}
			}
			return Moved();
		}

		/// Whether the positions of a function of this space are world positions now
		bool InWorld(Space space)
		{
			if (space == Space::Always)
				return true;
			auto current = CurrentRenderSpace();
			switch (space)
			{
			case Space::Drawn: return current.World();
			case Space::View3D: return current.view3D;
			case Space::Model: return current.view3D && !current.modelIdentity;
			default: return true;
			}
		}

		/// Pushes a Vector from outside a wrapper, where its metatable isn't an upvalue
		void PushVector(const lua::Api& api, lua::lua_State* L, const math::Vector3d& value)
		{
			api.getfield(L, lua::RegistryIndex, "Vector");
			lua::PushVector(api, L, value, api.gettop(L));
			api.remove(L, -2);
		}

		/// table[field] += shift, for a Vector field of the table at an absolute index
		void ShiftField(const lua::Api& api, lua::lua_State* L, int table, const char* field, const math::Vector3d& shift)
		{
			if (!field || api.type(L, table) != lua::Table)
				return;
			api.getfield(L, table, field);
			auto vector = lua::VectorRef::At(api, L, -1);
			api.settop(L, -2);
			if (!vector)
				return;
			PushVector(api, L, vector->Get() + shift);
			api.setfield(L, table, field);
		}

		/// Replaces the table at an absolute index with a shallow copy, so the caller's own table isn't changed
		void CopyTable(const lua::Api& api, lua::lua_State* L, int index)
		{
			api.createtable(L, 0, 8);
			int copy = api.gettop(L);
			api.pushnil(L);
			while (api.next(L, index))
			{
				api.pushvalue(L, -2);
				api.insert(L, -2);
				api.rawset(L, copy);
			}
			api.insert(L, index);
			api.remove(L, index + 1);
		}

		int PositionsWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = FrameOf(api, L);
			if (!frame)
				return wrapping::CallOriginal(L);
			const auto& spec = *static_cast<const Spec*>(api.touserdata(L, wrapping::Data));
			if (!InWorld(spec.space))
				return wrapping::CallOriginal(L);

			int arguments = api.gettop(L);
			for (int i = 1; i <= arguments && i <= 8; ++i)
			{
				if (!(spec.arguments & At(i)))
					continue;
				if (auto vector = wrapping::VectorArgument(L, i))
					wrapping::ReplaceVector(L, i, *vector - *frame);
			}
			if (spec.argumentFields[0] && arguments >= 1 && api.type(L, 1) == lua::Table)
			{
				CopyTable(api, L, 1);
				for (const auto* field : spec.argumentFields)
					ShiftField(api, L, 1, field, -*frame);
			}
			// the caller's matrices get themselves back afterwards
			std::array<std::optional<std::pair<lua::MatrixRef, math::Matrix4x4d>>, 2> matrices{};
			std::size_t moved = 0;
			bool relative = spec.relativeWhen && spec.relativeWhen <= arguments && api.toboolean(L, spec.relativeWhen);
			for (int i = 1; i <= arguments && i <= 8 && !relative && moved < matrices.size(); ++i)
			{
				if (!(spec.matrixArguments & At(i)))
					continue;
				if (auto matrix = lua::MatrixRef::At(api, L, i))
				{
					auto value = matrix->Get();
					matrices[moved++].emplace(*matrix, value);
					matrix->SetTranslation(value.Translation() - *frame);
				}
			}

			int results = wrapping::CallOriginal(L);
			for (std::size_t i = 0; i < moved; ++i)
				matrices[i]->first.Set(matrices[i]->second);
			for (int i = 1; i <= results && i <= 8; ++i)
			{
				if (!(spec.matrixResults & At(i)))
					continue;
				if (auto matrix = lua::MatrixRef::At(api, L, i))
					matrix->SetTranslation(matrix->Translation() + *frame);
			}
			for (int i = 1; i <= results && i <= 8; ++i)
			{
				if (!(spec.results & At(i)))
					continue;
				if (auto vector = wrapping::VectorArgument(L, i))
					wrapping::ReplaceVector(L, i, *vector + *frame);
			}
			if (results >= 1)
			{
				for (const auto* field : spec.resultFields)
					ShiftField(api, L, 1, field, *frame);
			}
			return results;
		}

		/// The double the server sent, while the entity is still there, else where the client has it
		int GetPosWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = engine::ClientFrame();
			if (!frame)
				return wrapping::CallOriginal(L);
			auto handle = lua::EntityHandleAt(api, L, 1);
			int results = wrapping::CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(api, L, 1) : std::nullopt;
			if (!vector)
				return results;
			auto placedAt = handle && Placing() ? PlacedOrigin(*handle) : std::nullopt;
			auto position = vector->Get() + (placedAt ? *placedAt : *frame);
			if (handle && !placedAt)
				position = ExactOrigin(*handle, vector->Floats(), *frame);
			wrapping::ReplaceVector(L, 1, position);
			return results;
		}

		/// A bone's translation from Entity:GetBoneMatrix or GetBonePosition in world space: the double kept from
		/// setting up a far entity's bones, else the floats from where they're measured
		math::Vector3d BoneInWorld(std::optional<std::uint32_t> handle, int bone, const math::Vector3d& floats,
			const std::optional<math::Vector3d>& from)
		{
			if (handle)
			{
				if (auto exact = ExactBone(*handle, bone, mirror::Narrow(floats)))
					return *exact;
			}
			return from ? floats + *from : floats;
		}

		int BoneMatrixWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			if (!engine::ClientFrame())
				return wrapping::CallOriginal(L);
			auto handle = lua::EntityHandleAt(api, L, 1);
			int bone = static_cast<int>(api.tonumber(L, 2));
			auto from = FrameOf(api, L);
			int results = wrapping::CallOriginal(L);
			if (auto matrix = results >= 1 ? lua::MatrixRef::At(api, L, 1) : std::nullopt)
				matrix->SetTranslation(BoneInWorld(handle, bone, matrix->Translation(), from));
			return results;
		}

		int BonePositionWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			if (!engine::ClientFrame())
				return wrapping::CallOriginal(L);
			auto handle = lua::EntityHandleAt(api, L, 1);
			int bone = static_cast<int>(api.tonumber(L, 2));
			auto from = FrameOf(api, L);
			int results = wrapping::CallOriginal(L);
			if (auto vector = results >= 1 ? wrapping::VectorArgument(L, 1) : std::nullopt)
				wrapping::ReplaceVector(L, 1, BoneInWorld(handle, bone, *vector, from));
			return results;
		}

		/// Where each particle effect Lua made is, in world space, by its userdata
		std::unordered_map<const void*, math::Vector3d>& EffectOrigins()
		{
			static std::unordered_map<const void*, math::Vector3d> origins;
			return origins;
		}

		constexpr std::size_t MaxEffectOrigins = 4096;

		void RememberEffect(const void* effect, const math::Vector3d& origin)
		{
			auto& origins = EffectOrigins();
			if (origins.size() >= MaxEffectOrigins)
				origins.clear();
			origins[effect] = origin;
		}

		/// CreateParticleSystemNoEntity(name, pos, ang)
		int CreateEffectWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = Moved();
			auto position = frame ? wrapping::VectorArgument(L, 2) : std::nullopt;
			if (position)
				wrapping::ReplaceVector(L, 2, *position - *frame);
			int results = wrapping::CallOriginal(L);
			if (position && results >= 1 && api.type(L, 1) == lua::Userdata)
				RememberEffect(api.topointer(L, 1), *position);
			return results;
		}

		/// CNewParticleEffect:SetControlPoint(id, value). Control point 0 is where the effect is. The others hold positions
		/// or plain data (colours, sizes): one nearer the effect than the world's origin is a position
		int SetControlPointWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = Moved();
			auto value = frame ? wrapping::VectorArgument(L, 3) : std::nullopt;
			if (!value)
				return wrapping::CallOriginal(L);
			const void* effect = api.topointer(L, 1);
			bool position = true;
			if (api.tonumber(L, 2) == 0.0)
				RememberEffect(effect, *value);
			else
			{
				const auto& origins = EffectOrigins();
				auto found = origins.find(effect);
				auto anchor = found != origins.end() ? found->second : *frame;
				position = math::LengthSqr(*value - anchor) < math::LengthSqr(*value);
			}
			if (position)
				wrapping::ReplaceVector(L, 3, *value - *frame);
			return wrapping::CallOriginal(L);
		}

		/// IMesh:DrawSkinned(bones, relative). Without relative the bones are world-space matrices
		int DrawSkinnedWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = Moved();
			if (!frame || api.type(L, 2) != lua::Table || api.toboolean(L, 3))
				return wrapping::CallOriginal(L);
			// the caller's matrices get themselves back afterwards
			std::vector<std::pair<lua::MatrixRef, math::Matrix4x4d>> moved;
			for (int i = 1;; ++i)
			{
				api.pushnumber(L, i);
				api.rawget(L, 2);
				auto matrix = lua::MatrixRef::At(api, L, -1);
				api.settop(L, -2);
				if (!matrix)
					break;
				auto value = matrix->Get();
				moved.emplace_back(*matrix, value);
				matrix->SetTranslation(value.Translation() - *frame);
			}
			int results = wrapping::CallOriginal(L);
			for (const auto& [matrix, value] : moved)
				matrix.Set(value);
			return results;
		}

		/// Entity's __newindex. Entity:SetRenderOrigin is Lua setting ent.m_RenderOrigin, which keeps the Vector in the
		/// entity's table and copies it in for C++. C++ gets it from the frame, and the table keeps the caller's own
		int EntityNewIndexWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto frame = Moved();
			std::size_t length = 0;
			const char* key = api.type(L, 2) == lua::String ? api.tolstring(L, 2, &length) : nullptr;
			auto world = frame && key && std::string_view(key, length) == "m_RenderOrigin" ? wrapping::VectorArgument(L, 3)
																						  : std::nullopt;
			if (!world)
				return wrapping::CallOriginal(L);
			api.settop(L, 3);
			api.pushvalue(L, wrapping::Original);
			api.pushvalue(L, 1);
			api.pushvalue(L, 2);
			PushVector(api, L, *world - *frame);
			api.call(L, 3, 0);
			if (wrapping::CallMethod(L, "GetTable", 1) && api.type(L, -1) == lua::Table)
			{
				api.pushvalue(L, 2);
				api.pushvalue(L, 3);
				api.rawset(L, -3);
			}
			return 0;
		}

		/// Entity:GetLocalPos, GetNetworkOrigin and SetLocalPos. Without a parent the local position is the world one,
		/// and with one it's left as it is. A client-only entity has no network origin
		enum class LocalPosition
		{
			Get,
			Network,
			Set,
		};
		constexpr LocalPosition GetLocal = LocalPosition::Get;
		constexpr LocalPosition GetNetwork = LocalPosition::Network;
		constexpr LocalPosition SetLocal = LocalPosition::Set;

		bool HasParent(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			int top = api.gettop(L);
			bool parent = false;
			if (wrapping::CallMethod(L, "GetParent", 1) && wrapping::CallMethodOn(L, api.gettop(L), "IsValid", 1))
				parent = api.toboolean(L, -1) != 0;
			api.settop(L, top);
			return parent;
		}

		int LocalPositionWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto which = *static_cast<const LocalPosition*>(api.touserdata(L, wrapping::Data));
			auto frame = Moved();
			auto handle = lua::EntityHandleAt(api, L, 1);
			if (!frame || !handle || HasParent(L))
				return wrapping::CallOriginal(L);
			if (which == LocalPosition::Network && static_cast<int>(*handle & (EntityEntries - 1)) >= NetworkedEntries)
				return wrapping::CallOriginal(L);
			if (which == LocalPosition::Set)
			{
				if (auto position = wrapping::VectorArgument(L, 2))
					wrapping::ReplaceVector(L, 2, *position - *frame);
				return wrapping::CallOriginal(L);
			}
			int results = wrapping::CallOriginal(L);
			if (auto vector = results >= 1 ? lua::VectorRef::At(api, L, 1) : std::nullopt)
				vector->Set(ExactOrigin(*handle, vector->Floats(), *frame));
			return results;
		}

		/// GMod's type for an IMesh
		constexpr std::uint8_t TypeMesh = 28;

		/// The frame a mesh being built has its positions from, decided at mesh.Begin. Its vertices are all drawn at
		/// mesh.End, in the same space. An IMesh built with mesh.Begin(imesh, ...) is drawn later, in whatever space
		/// it's drawn in, so its positions go in as they are
		std::optional<math::Vector3d> meshFrame;

		int MeshBeginWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			bool stored = api.type(L, 1) == lua::Userdata && lua::TypeOf(api.touserdata(L, 1)) == TypeMesh;
			auto frame = Moved();
			meshFrame = !stored && frame && CurrentRenderSpace().World() ? frame : std::nullopt;
			return wrapping::CallOriginal(L);
		}

		int MeshPositionWrapper(lua::lua_State* L)
		{
			auto position = meshFrame ? wrapping::VectorArgument(L, 1) : std::nullopt;
			if (position)
				wrapping::ReplaceVector(L, 1, *position - *meshFrame);
			return wrapping::CallOriginal(L);
		}

		/// Where a clip plane's normal is: Entity:SetRenderClipPlane(normal, distance), render.PushCustomClipPlane(normal,
		/// distance). The distance follows it
		constexpr int MethodPlane = 2;
		constexpr int LibraryPlane = 1;

		/// A world plane's distance, from the frame
		int ClipPlaneWrapper(lua::lua_State* L)
		{
			const auto& api = wrapping::Lua();
			int normalAt = *static_cast<const int*>(api.touserdata(L, wrapping::Data));
			auto frame = Moved();
			auto normal = frame ? wrapping::VectorArgument(L, normalAt) : std::nullopt;
			if (!normal || api.type(L, normalAt + 1) != lua::Number)
				return wrapping::CallOriginal(L);
			api.pushnumber(L, api.tonumber(L, normalAt + 1) - math::Dot(*normal, *frame));
			api.insert(L, normalAt + 1);
			api.remove(L, normalAt + 2);
			return wrapping::CallOriginal(L);
		}

		/// Per thread, what each call into Lua still has to convert on its way out
		thread_local std::vector<const HookSpec*> calls;

		const HookSpec* HookNamed(std::string_view name)
		{
			for (const auto& hook : Hooks)
			{
				if (hook.name == name)
					return &hook;
			}
			return nullptr;
		}

		/// The function being called is the entity's own CalcAbsolutePosition
		bool CallsEntityPosition(const lua::Api& api, lua::lua_State* L, int function, int arguments)
		{
			if (arguments != 3 || api.type(L, function + 1) != lua::Userdata || !lua::VectorRef::At(api, L, function + 2))
				return false;
			api.getfield(L, function + 1, EntityPosition.name.data());
			bool same = api.rawequal(L, -1, function) != 0;
			api.settop(L, -2);
			return same;
		}

		/// The world's ground, drawn from the hooks the game runs around its frame
		void DrawWorld(const lua::Api& api, lua::lua_State* L, int name, int arguments)
		{
			std::size_t length = 0;
			const char* text = api.tolstring(L, name, &length);
			std::string_view hook(text, length);
			if (hook == "PreRender")
				return PrepareGround(api, L);
			if (hook != "PreDrawOpaqueRenderables")
				return;
			// after the name and the gamemode: depth, skybox, 3D skybox
			int first = name + 2;
			bool depth = arguments >= 3 && api.toboolean(L, first);
			bool skybox3d = arguments >= 5 && api.toboolean(L, first + 2);
			DrawGround(api, L, depth, skybox3d);
		}

		/// hook.Call(name, gamemode, ...) from C++
		void ObserveCall(bool entering, lua::lua_State* L, int arguments, int results, int status)
		{
			if (L != Current().client.load())
				return;
			const auto* api = lua::LoadedApi();
			if (!entering)
			{
				if (calls.empty())
					return;
				const auto* hook = calls.back();
				calls.pop_back();
				auto frame = Moved();
				// on an error there's only the error on top
				if (!hook || !frame || status != 0 || results < 1)
					return;
				int first = api->gettop(L) - results + 1;
				if (first < 1)
					return;
				if (hook->resultOrigin && api->type(L, first) == lua::Table)
				{
					// the table may be one Lua keeps: the frame's copy goes back to C++
					CopyTable(*api, L, first);
					ShiftField(*api, L, first, "origin", -*frame);
				}
				if (hook->resultPosition)
				{
					if (auto vector = lua::VectorRef::At(*api, L, first))
					{
						PushVector(*api, L, vector->Get() - *frame);
						api->insert(L, first);
						api->remove(L, first + 1);
					}
				}
				return;
			}

			const HookSpec* hook = nullptr;
			auto frame = Moved();
			int name = api->gettop(L) - arguments + 1;
			// the hook's own arguments come after its name and the gamemode
			int first = name + 2;
			if (arguments >= 2 && api->type(L, name) == lua::String && api->type(L, name + 1) == lua::Table)
				DrawWorld(*api, L, name, arguments);
			if (frame && arguments >= 2 && api->type(L, name) == lua::String && api->type(L, name + 1) == lua::Table)
			{
				std::size_t length = 0;
				const char* text = api->tolstring(L, name, &length);
				hook = HookNamed({text, length});
			}
			else if (frame && CallsEntityPosition(*api, L, name - 1, arguments))
			{
				hook = &EntityPosition;
				// a method: the entity, then its arguments
				first = name;
			}
			calls.push_back(hook);
			if (!hook)
				return;
			for (int i = 1; i <= 8 && first + i - 1 <= api->gettop(L); ++i)
			{
				if (!(hook->arguments & At(i)))
					continue;
				int index = first + i - 1;
				if (auto vector = lua::VectorRef::At(*api, L, index))
				{
					PushVector(*api, L, vector->Get() + *frame);
					api->insert(L, index);
					api->remove(L, index + 1);
				}
			}
			if (hook->tableArgument)
				ShiftField(*api, L, first + hook->tableArgument - 1, "origin", *frame);
		}

		std::expected<void, std::string> Install(lua::lua_State* L)
		{
			const auto* api = lua::LoadedApi();
			if (!api)
				return std::unexpected("lua_shared.dll's API isn't loaded");
			if (auto vectors = lua::InstallVectorLibrary(*api, L); !vectors)
				return std::unexpected(std::format("Vector: {}", vectors.error()));
			// world-space matrices are far out like positions are
			if (auto matrices = lua::InstallMatrixLibrary(*api, L); !matrices)
				Log::Warning("client lua: VMatrix: {}", matrices.error());
			if (auto wrapped = wrapping::Wrap(*api, L, "Entity", "GetPos", &GetPosWrapper); !wrapped)
				return wrapped;
			int missing = 0;
			for (const auto& method : Methods)
			{
				if (auto wrapped = wrapping::WrapWith(*api, L, method.table, method.field, &PositionsWrapper, &method.spec); !wrapped)
				{
					Log::Warning("client lua: not wrapped: {}", wrapped.error());
					++missing;
				}
			}
			for (const auto& function : Functions)
			{
				auto wrapped = function.table
					? wrapping::WrapLibraryWith(*api, L, function.table, function.field, &PositionsWrapper, &function.spec)
					: wrapping::WrapGlobalWith(*api, L, function.field, &PositionsWrapper, &function.spec);
				if (!wrapped)
				{
					Log::Warning("client lua: not wrapped: {}", wrapped.error());
					++missing;
				}
			}
			if (auto wrapped = wrapping::WrapGlobalWith(*api, L, "CreateParticleSystemNoEntity", &CreateEffectWrapper, nullptr); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapWith(*api, L, "CNewParticleEffect", "SetControlPoint", &SetControlPointWrapper, nullptr); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapWith(*api, L, "IMesh", "DrawSkinned", &DrawSkinnedWrapper, nullptr); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapWith(*api, L, "Entity", "GetBoneMatrix", &BoneMatrixWrapper, nullptr); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapWith(*api, L, "Entity", "GetBonePosition", &BonePositionWrapper, nullptr); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			for (auto [name, which] : {std::pair{"GetLocalPos", &GetLocal}, std::pair{"GetNetworkOrigin", &GetNetwork},
					 std::pair{"SetLocalPos", &SetLocal}})
			{
				if (auto wrapped = wrapping::WrapWith(*api, L, "Entity", name, &LocalPositionWrapper, which); !wrapped)
				{
					Log::Warning("client lua: not wrapped: {}", wrapped.error());
					++missing;
				}
			}
			for (auto functions : {lua::SharedAnchoredFunctions(), lua::ClientAnchoredFunctions()})
			{
				if (auto anchored = lua::InstallAnchoredFunctions(*api, L, functions); !anchored)
				{
					Log::Warning("client lua: not wrapped: {}", anchored.error());
					++missing;
				}
			}
			if (auto objects = InstallWorldObjects(*api, L); !objects)
			{
				Log::Warning("client lua: not wrapped: {}", objects.error());
				++missing;
			}
			if (auto effects = InstallEffectData(*api, L, Current().binary); !effects)
			{
				Log::Warning("client lua: not wrapped: {}", effects.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapLibrary(*api, L, "mesh", "Begin", &MeshBeginWrapper); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapLibrary(*api, L, "mesh", "Position", &MeshPositionWrapper); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::Wrap(*api, L, "Entity", "__newindex", &EntityNewIndexWrapper); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapWith(*api, L, "Entity", "SetRenderClipPlane", &ClipPlaneWrapper, &MethodPlane); !wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto wrapped = wrapping::WrapLibraryWith(*api, L, "render", "PushCustomClipPlane", &ClipPlaneWrapper, &LibraryPlane);
				!wrapped)
			{
				Log::Warning("client lua: not wrapped: {}", wrapped.error());
				++missing;
			}
			if (auto far = InstallFarEntityFunctions(*api, L); !far)
			{
				Log::Warning("client lua: not wrapped: {}", far.error());
				++missing;
			}
			if (auto net = lua::InstallWideNetVectors(*api, L); !net)
			{
				Log::Warning("client lua: not wrapped: {}", net.error());
				++missing;
			}
			Log::Info("client lua: world space, {} functions not found", missing);
			if (auto ground = InstallGroundRenderer(*api, L); !ground)
				Log::Warning("client lua: {}", ground.error());
			return {};
		}

		void FrameMoved(const math::Vector3d&, const math::Vector3d& to)
		{
			ShiftLights(to);
		}

		void Rendered(const math::Vector3d& frame, const math::Vector3d& player)
		{
			PlaceProjectedTextures(Current().client.load(), frame, player);
		}

		void InitLuaClassesHook(void* luaInterface)
		{
			auto& state = Current();
			state.original(luaInterface);
			state.client = nullptr;
			if (!engine::WideOrigins())
				return;
			auto* L = lua::StateOf(ReadAt<void*>(state.binary.luaInterfaceGlobal));
			if (!L)
				return Log::Warning("client lua: no client lua_State");
			if (auto installed = Install(L); !installed)
				return Log::Warning("client lua: {}", installed.error());
			state.client = L;
		}
	}

	std::expected<void, std::string> ClientLuaPatch::Apply(const ModuleImage& image)
	{
		auto binary = ClientBinary::Shared(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto& state = Current();
		state.binary = *binary;
		SetRenderSpaceBinary(*binary);
		SetFarEntitiesBinary(*binary, image);
		OnFrameMoved(&FrameMoved);
		OnRendered(&Rendered);
		auto detour = Detour::Create(reinterpret_cast<void*>(binary->initLuaClasses), reinterpret_cast<void*>(&InitLuaClassesHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<State::InitLuaClassesFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		lua::SetCallObserver(&ObserveCall);
		return {};
	}
}
