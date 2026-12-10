#include "gmx/vphysics/constraint_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/math/transform.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/vphysics/constraint_sites.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/pulley_points.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		struct Setup
		{
			const char* name;
			const Site* site;
			std::uintptr_t ConstraintSites::* creator;
		};

		constexpr Setup Setups[] = {
			{"ballsocket", &sites::BallsocketSetup, &ConstraintSites::ballsocket},
			{"fixed", &sites::FixedSetup, &ConstraintSites::fixed},
			{"hinge", &sites::HingeSetup, &ConstraintSites::hinge},
			{"length", &sites::LengthSetup, &ConstraintSites::length},
			{"ragdoll", &sites::RagdollSetup, &ConstraintSites::ragdoll},
			{"sliding", &sites::SlidingSetup, &ConstraintSites::sliding},
			{"pulley", &sites::PulleySetup, &ConstraintSites::pulley},
		};

		// parameter layouts, from the shipped DLL's use of them
		constexpr std::size_t Breakable = 24;
		namespace Fixed { constexpr std::size_t Relative = 0; }
		namespace Sliding
		{
			constexpr std::size_t Relative = 0;
			constexpr std::size_t Axis = 48;
			constexpr std::size_t LimitMin = 48 + 12 + Breakable;
			constexpr std::size_t LimitMax = LimitMin + 4;
		}
		namespace Ballsocket { constexpr std::size_t Positions = 0; }
		namespace Length
		{
			constexpr std::size_t Positions = Breakable;
			constexpr std::size_t Total = Breakable + 24;
			constexpr std::size_t Minimum = Total + 4;
		}
		namespace Ragdoll
		{
			constexpr std::size_t ToReference = Breakable;
			constexpr std::size_t ToAttached = Breakable + 48;
		}
		namespace Hinge
		{
			constexpr std::size_t WorldPosition = 0;
			constexpr std::size_t WorldAxis = 12;
		}
		namespace Pulley
		{
			constexpr std::size_t PulleyPositions = Breakable;
			constexpr std::size_t ObjectPositions = Breakable + 24;
			constexpr std::size_t Total = Breakable + 48;
		}
		namespace Spring
		{
			constexpr std::size_t Start = 16;
			constexpr std::size_t End = 28;
			constexpr std::size_t UseLocal = 40;
		}

		using CreatorFn = void* (*)(void* world, GamePhysicsObject* reference, GamePhysicsObject* attached, void* group, std::byte* params);
		using SpringFn = void* (*)(void* world, GamePhysicsObject* start, GamePhysicsObject* end, std::byte* params);
		using AnchorFn = void (*)(void* hinge, int index, const float* local);
#if defined(_WIN32)
		using PulleyInitFn = void (*)(void* pulley, const void* blueprint);
#else
		/// hk_Pulley_Constraint's constructors, the init inlined in both
		using PulleyInitFn = void (*)(void* pulley, void* environment, const void* blueprint, void* first, void* second);
#endif

		enum Kind
		{
			KindFixed,
			KindBallsocket,
			KindHinge,
			KindLength,
			KindRagdoll,
			KindSliding,
			KindPulley,
			Kinds,
		};

		struct State
		{
			std::vector<Detour> detours;
			std::array<CreatorFn, Kinds> originals{};
			SpringFn originalSpring = nullptr;
			AnchorFn originalAnchor = nullptr;
			PulleyInitFn originalPulleyInit = nullptr;
			/// Linux: the second constructor
			PulleyInitFn originalPulleyInitInSystem = nullptr;
			std::atomic<ConstraintSourceProvider> provider = nullptr;
			/// sites::HavanaConstraint
			std::ptrdiff_t havanaConstraintOffset = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// While a hinge is being made, where its anchors really are
		struct HingeAnchors
		{
			std::array<math::Matrix3x4d, 2> objects;
			math::Vector3d world;
		};
		thread_local std::optional<HingeAnchors> hingeAnchors;

		/// While a far pulley is being made: its points, and the Havana pulley once made
		struct PendingPulley
		{
			std::array<IvpPoint, 2> points;
			void* pulley = nullptr;
		};
		thread_local std::optional<PendingPulley> pendingPulley;

		template <class T>
		T Get(const std::byte* params, std::size_t offset)
		{
			T value;
			std::memcpy(&value, params + offset, sizeof(T));
			return value;
		}

		template <class T>
		void Put(std::byte* params, std::size_t offset, const T& value)
		{
			std::memcpy(params + offset, &value, sizeof(T));
		}

		std::optional<math::Matrix3x4d> Frame(GamePhysicsObject* object)
		{
			auto objects = DoublePhysicsObjects();
			if (!objects || !object)
				return std::nullopt;
			auto pose = objects->GetPosition(object);
			return math::AngleMatrix(pose.angles, pose.position);
		}

		struct Pair
		{
			math::Matrix3x4d reference;
			math::Matrix3x4d attached;

			double Distance() const
			{
				auto far = [](const math::Vector3d& v) { return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}); };
				return std::max(far(reference.Origin()), far(attached.Origin()));
			}
		};

		/// Both frames, when at least one of them is out where the game's floats fall short
		std::optional<Pair> FarPair(GamePhysicsObject* reference, GamePhysicsObject* attached)
		{
			auto r = Frame(reference);
			auto a = Frame(attached);
			if (!r || !a || (!IsFar(r->Origin()) && !IsFar(a->Origin())))
				return std::nullopt;
			return Pair{*r, *a};
		}

		std::optional<ConstraintSource> Source()
		{
			auto provider = Current().provider.load();
			return provider ? provider() : std::nullopt;
		}

		void FixRelative(std::byte* params, std::size_t offset, const Pair& pair)
		{
			auto ours = Relative(pair.reference, pair.attached);
			if (CloseEnough(Get<math::Matrix3x4f>(params, offset), ours, pair.Distance()))
				Put(params, offset, ours.ToFloat());
		}

		void FixFixed(const Pair& pair, std::byte* params)
		{
			FixRelative(params, Fixed::Relative, pair);
		}

		void FixSliding(const Pair& pair, std::byte* params)
		{
			FixRelative(params, Sliding::Relative, pair);

			auto source = Source();
			if (!source || !source->slideAxis)
				return;
			auto axis = SnapToAxis(UnitDirection(*source->slideAxis - source->Origin()));
			Put(params, Sliding::Axis, math::VectorIRotate(axis, pair.reference).ToFloat());

			// no limits when they're equal
			if (Get<float>(params, Sliding::LimitMin) == Get<float>(params, Sliding::LimitMax))
				return;
			auto limits = SlideEnds(axis, source->Origin(), *source->slideAxis, pair.attached.Origin());
			Put(params, Sliding::LimitMin, static_cast<float>(limits.min));
			Put(params, Sliding::LimitMax, static_cast<float>(limits.max));
		}

		void FixBallsocket(const Pair& pair, std::byte* params)
		{
			auto source = Source();
			if (!source)
				return;
			auto reference = math::VectorITransform(source->Origin(), pair.reference);
			auto attached = math::VectorITransform(source->Origin(), pair.attached);
			auto game = Get<std::array<math::Vector3f, 2>>(params, Ballsocket::Positions);
			if (CloseEnough(game[0], reference, pair.Distance()) && CloseEnough(game[1], attached, pair.Distance()))
				Put(params, Ballsocket::Positions, std::array{reference.ToFloat(), attached.ToFloat()});
		}

		double Residual(const math::Vector3f& game, const math::Vector3d& ours)
		{
			return math::Length(math::Vector3d(game) - ours);
		}

		void FixLength(const Pair& pair, std::byte* params)
		{
			auto source = Source();
			if (!source || !source->attachPoint)
				return;

			// the two ends can come swapped, by which object is the reference
			auto game = Get<std::array<math::Vector3f, 2>>(params, Length::Positions);
			auto a = source->Origin();
			auto b = *source->attachPoint;
			if (Residual(game[0], math::VectorITransform(b, pair.reference)) < Residual(game[0], math::VectorITransform(a, pair.reference)))
				std::swap(a, b);

			auto reference = math::VectorITransform(a, pair.reference);
			auto attached = math::VectorITransform(b, pair.attached);
			if (!CloseEnough(game[0], reference, pair.Distance()) || !CloseEnough(game[1], attached, pair.Distance()))
				return;
			Put(params, Length::Positions, std::array{reference.ToFloat(), attached.ToFloat()});

			// an explicit length wins; a measured one is the float distance plus addlength
			if (source->length && *source->length > 0.0)
				return;
			auto total = Get<float>(params, Length::Total);
			auto measured = math::Length(math::Vector3d(a.ToFloat()) - math::Vector3d(b.ToFloat()));
			auto corrected = static_cast<float>(total - measured + math::Length(a - b));
			if (Get<float>(params, Length::Minimum) == total)
				Put(params, Length::Minimum, corrected);
			Put(params, Length::Total, corrected);
		}

		void FixRagdoll(const Pair& pair, std::byte* params)
		{
			auto source = Source();
			if (!source)
				return;
			auto reference = Relative(pair.reference, source->frame);
			auto attached = Relative(pair.attached, source->frame);
			if (CloseEnough(Get<math::Matrix3x4f>(params, Ragdoll::ToReference), reference, pair.Distance()) &&
				CloseEnough(Get<math::Matrix3x4f>(params, Ragdoll::ToAttached), attached, pair.Distance()))
			{
				Put(params, Ragdoll::ToReference, reference.ToFloat());
				Put(params, Ragdoll::ToAttached, attached.ToFloat());
			}
		}

		/// The axis is fixed here, the anchors in AnchorHook while the original runs
		std::optional<HingeAnchors> FixHinge(const Pair& pair, std::byte* params)
		{
			auto source = Source();
			if (!source || !source->hingeAxis)
				return std::nullopt;
			if (!CloseEnough(Get<math::Vector3f>(params, Hinge::WorldPosition), source->Origin(), pair.Distance()))
				return std::nullopt;

			auto axis = SnapToAxis(UnitDirection(*source->hingeAxis - source->Origin()));
			Put(params, Hinge::WorldAxis, axis.ToFloat());
			return HingeAnchors{{pair.reference, pair.attached}, source->Origin()};
		}

		/// CPhysPulley's points are the entity's origin and its position2. Its length is addlength plus both sides measured
		/// in float, the second times the entity's own gearratio, which is 0 unless set (the params carry 1)
		std::optional<PendingPulley> FixPulley(const Pair& pair, std::byte* params)
		{
			auto source = Source();
			if (!source || !source->position2)
				return std::nullopt;

			auto game = Get<std::array<math::Vector3f, 2>>(params, Pulley::PulleyPositions);
			std::array<math::Vector3d, 2> points = {source->Origin(), *source->position2};
			if (!CloseEnough(game[0], points[0], pair.Distance()) || !CloseEnough(game[1], points[1], pair.Distance()))
				return std::nullopt;

			auto objects = Get<std::array<math::Vector3f, 2>>(params, Pulley::ObjectPositions);
			std::array<math::Vector3d, 2> ends = {math::VectorTransform(math::Vector3d(objects[0]), pair.reference),
				math::VectorTransform(math::Vector3d(objects[1]), pair.attached)};
			double gear = source->gearRatio.value_or(0.0);
			double total = source->addLength.value_or(0.0) + math::Length(ends[0] - points[0]) + gear * math::Length(ends[1] - points[1]);
			if (std::abs(Get<float>(params, Pulley::Total) - total) <= FloatSlack(pair.Distance()) * (2.0 + gear))
				Put(params, Pulley::Total, static_cast<float>(total));

			return PendingPulley{.points = {ToIvpPosition(points[0]), ToIvpPosition(points[1])}};
		}

		void* VTableOf(const void* object)
		{
			return ReadAt<void*>(reinterpret_cast<std::uintptr_t>(object));
		}

		void* PulleyCreatorHook(void* world, GamePhysicsObject* reference, GamePhysicsObject* attached, void* group, std::byte* params)
		{
			auto& state = Current();
			auto original = state.originals[KindPulley];
			auto pair = params ? FarPair(reference, attached) : std::nullopt;
			pendingPulley = pair ? FixPulley(*pair, params) : std::nullopt;
			auto constraint = original(world, reference, attached, group, params);
			auto pending = std::exchange(pendingPulley, std::nullopt);

			auto listed = constraint ? ReadAt<void*>(reinterpret_cast<std::uintptr_t>(constraint) + state.havanaConstraintOffset) : nullptr;
			if (!listed)
				return constraint;
			if (!pending || !pending->pulley)
			{
				ForgetPulley(listed);
				return constraint;
			}
			RegisterPulley(listed, {.pulley = pending->pulley, .owner = constraint, .listedVTable = VTableOf(listed),
				.pulleyVTable = VTableOf(pending->pulley), .points = pending->points});
			return constraint;
		}

#if defined(_WIN32)
		void PulleyInitHook(void* pulley, const void* blueprint)
		{
			Current().originalPulleyInit(pulley, blueprint);
			if (pendingPulley)
				pendingPulley->pulley = pulley;
		}
#else
		void PulleyInitHook(void* pulley, void* environment, const void* blueprint, void* first, void* second)
		{
			Current().originalPulleyInit(pulley, environment, blueprint, first, second);
			if (pendingPulley)
				pendingPulley->pulley = pulley;
		}

		void PulleyInitInSystemHook(void* pulley, void* system, const void* blueprint, void* first, void* second)
		{
			Current().originalPulleyInitInSystem(pulley, system, blueprint, first, second);
			if (pendingPulley)
				pendingPulley->pulley = pulley;
		}
#endif

		template <Kind kind>
		void* CreatorHook(void* world, GamePhysicsObject* reference, GamePhysicsObject* attached, void* group, std::byte* params)
		{
			auto& state = Current();
			auto original = state.originals[kind];
			auto pair = params ? FarPair(reference, attached) : std::nullopt;
			if (!pair)
				return original(world, reference, attached, group, params);

			if constexpr (kind == KindHinge)
			{
				hingeAnchors = FixHinge(*pair, params);
				auto constraint = original(world, reference, attached, group, params);
				hingeAnchors.reset();
				return constraint;
			}
			else
			{
				if constexpr (kind == KindFixed)
					FixFixed(*pair, params);
				else if constexpr (kind == KindBallsocket)
					FixBallsocket(*pair, params);
				else if constexpr (kind == KindLength)
					FixLength(*pair, params);
				else if constexpr (kind == KindRagdoll)
					FixRagdoll(*pair, params);
				else if constexpr (kind == KindSliding)
					FixSliding(*pair, params);
				return original(world, reference, attached, group, params);
			}
		}

		void AnchorHook(void* hinge, int index, const float* local)
		{
			auto& state = Current();
			if (!hingeAnchors || index < 0 || index > 1)
				return state.originalAnchor(hinge, index, local);

			auto ours = math::VectorITransform(hingeAnchors->world, hingeAnchors->objects[static_cast<std::size_t>(index)]);
			auto metres = ToIvpPosition(ours);
			std::array<float, 3> exact{static_cast<float>(metres.x), static_cast<float>(metres.y), static_cast<float>(metres.z)};

			// the game's anchor is in metres, so is its slack
			double slack = FloatSlack(math::Length(hingeAnchors->world)) * MetresPerInch;
			for (std::size_t i = 0; i < 3; ++i)
			{
				if (std::abs(local[i] - exact[i]) > slack)
					return state.originalAnchor(hinge, index, local);
			}
			state.originalAnchor(hinge, index, exact.data());
		}

		/// phys_spring passes world ends; given in local space vphysics keeps them exact
		void* SpringHook(void* world, GamePhysicsObject* start, GamePhysicsObject* end, std::byte* params)
		{
			auto& state = Current();
			auto pair = params ? FarPair(start, end) : std::nullopt;
			auto source = pair ? Source() : std::nullopt;
			if (!pair || !source || !source->springAxis || Get<bool>(params, Spring::UseLocal))
				return state.originalSpring(world, start, end, params);

			// m_start and m_end get swapped so the end is nearer the end object
			auto gameStart = Get<math::Vector3f>(params, Spring::Start);
			auto a = source->Origin();
			auto b = *source->springAxis;
			if (Residual(gameStart, b) < Residual(gameStart, a))
				std::swap(a, b);
			if (!CloseEnough(gameStart, a, pair->Distance()) || !CloseEnough(Get<math::Vector3f>(params, Spring::End), b, pair->Distance()))
				return state.originalSpring(world, start, end, params);

			Put(params, Spring::Start, math::VectorITransform(a, pair->reference).ToFloat());
			Put(params, Spring::End, math::VectorITransform(b, pair->attached).ToFloat());
			Put(params, Spring::UseLocal, true);
			return state.originalSpring(world, start, end, params);
		}

		/// The E8 call targets in the first bytes of a function
		std::vector<std::uintptr_t> CallsFrom(std::uintptr_t function, std::size_t reach)
		{
			std::vector<std::uintptr_t> targets;
			for (std::size_t at = 0; at + 5 <= reach; ++at)
			{
				if (ReadAt<std::uint8_t>(function + at) == 0xE8)
					targets.push_back(RelativeTarget(function + at + 1));
			}
			return targets;
		}

		template <class Fn>
		std::expected<void, std::string> Hook(State& state, std::uintptr_t target, Fn hook, Fn& original)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(hook));
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			state.detours.push_back(std::move(*detour));
			return {};
		}
	}

	void SetConstraintSourceProvider(ConstraintSourceProvider provider)
	{
		Current().provider = provider;
	}

	std::expected<ConstraintSites, std::string> ConstraintSites::Locate(const ModuleImage& image)
	{
		auto creatorPattern = sites::ConstraintCreatorPattern.Get();
		if (!creatorPattern)
			return std::unexpected(creatorPattern.error());
		auto creatorReach = sites::ConstraintCreatorReach.Get();
		if (!creatorReach)
			return std::unexpected(creatorReach.error());
		auto creatorSignature = Signature::Parse(*creatorPattern);
		if (!creatorSignature)
			return std::unexpected(creatorSignature.error());
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		std::vector<std::uintptr_t> creators;
		for (auto offset : creatorSignature->FindAll(image.code))
			creators.push_back(code + offset);

		ConstraintSites found;
		for (const auto& setup : Setups)
		{
			auto function = setup.site->Resolve(image);
			if (!function)
				return std::unexpected(function.error());

			std::vector<std::uintptr_t> callers;
			for (auto creator : creators)
			{
				auto calls = CallsFrom(creator, *creatorReach);
				if (std::ranges::find(calls, function->Address()) != calls.end())
					callers.push_back(creator);
			}
			if (callers.size() != 1)
				return std::unexpected(std::format("{} creators call the {} setup, expected one", callers.size(), setup.name));
			found.*setup.creator = callers.front();
		}

		auto spring = sites::SpringCreator.Resolve(image);
		if (!spring)
			return std::unexpected(spring.error());
		found.spring = spring->Address();

		auto anchor = sites::HingeAnchor.Resolve(image);
		if (!anchor)
			return std::unexpected(anchor.error());
		found.hingeAnchor = anchor->Address();

		auto pulleyInit = sites::PulleyInit.Resolve(image);
		if (!pulleyInit)
			return std::unexpected(pulleyInit.error());
		found.pulleyInit = pulleyInit->Address();
#if !defined(_WIN32)
		auto pulleyInitInSystem = sites::PulleyInitInSystem.Resolve(image);
		if (!pulleyInitInSystem)
			return std::unexpected(pulleyInitInSystem.error());
		found.pulleyInitInSystem = pulleyInitInSystem->Address();
#endif
		return found;
	}

	std::expected<void, std::string> ConstraintPatch::Apply(const ModuleImage& image)
	{
		auto found = ConstraintSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto havanaConstraint = sites::HavanaConstraint.Get();
		if (!havanaConstraint)
			return std::unexpected(havanaConstraint.error());

		auto& state = Current();
		state.havanaConstraintOffset = *havanaConstraint;
		auto& o = state.originals;
		for (auto hooked : {
				 Hook(state, found->fixed, &CreatorHook<KindFixed>, o[KindFixed]),
				 Hook(state, found->ballsocket, &CreatorHook<KindBallsocket>, o[KindBallsocket]),
				 Hook(state, found->hinge, &CreatorHook<KindHinge>, o[KindHinge]),
				 Hook(state, found->length, &CreatorHook<KindLength>, o[KindLength]),
				 Hook(state, found->ragdoll, &CreatorHook<KindRagdoll>, o[KindRagdoll]),
				 Hook(state, found->sliding, &CreatorHook<KindSliding>, o[KindSliding]),
				 Hook(state, found->pulley, &PulleyCreatorHook, o[KindPulley]),
				 Hook(state, found->pulleyInit, &PulleyInitHook, state.originalPulleyInit),
				 Hook(state, found->spring, &SpringHook, state.originalSpring),
				 Hook(state, found->hingeAnchor, &AnchorHook, state.originalAnchor),
			 })
		{
			if (!hooked)
			{
				state.detours.clear();
				return hooked;
			}
		}
#if !defined(_WIN32)
		if (auto hooked = Hook(state, found->pulleyInitInSystem, &PulleyInitInSystemHook, state.originalPulleyInitInSystem); !hooked)
		{
			state.detours.clear();
			return hooked;
		}
#endif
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
