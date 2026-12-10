#include "gmx/vphysics/broadphase_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/broadphase_sites.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/preserving_thunk.h"
#include "gmx/vphysics/vphysics_binary.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		constexpr std::size_t FunctionReach = 0x300;

		/// The IVP_OV fields the hooks read, from sites::
		struct Layout
		{
			std::ptrdiff_t elementCenter = 0;
			std::ptrdiff_t elementRadius = 0;
			std::ptrdiff_t elementObject = 0;
			std::ptrdiff_t nodeRasterLevel = 0;
			std::ptrdiff_t nodeSizeLevel = 0;
			std::ptrdiff_t nodeChildren = 0;
			std::ptrdiff_t nodeElements = 0;
			std::ptrdiff_t managerPartners = 0;
		};

		std::expected<Layout, std::string> LoadLayout()
		{
			std::optional<std::string> error;
			auto get = [&](const auto& value) {
				auto got = value.Get();
				if (!got && !error)
					error = got.error();
				return got ? *got : std::remove_cvref_t<decltype(*got)>{};
			};
			Layout layout{
				.elementCenter = get(sites::OvElementCenter),
				.elementRadius = get(sites::OvElementRadius),
				.elementObject = get(sites::OvElementObject),
				.nodeRasterLevel = get(sites::OvNodeRasterLevel),
				.nodeSizeLevel = get(sites::OvNodeSizeLevel),
				.nodeChildren = get(sites::OvNodeChildren),
				.nodeElements = get(sites::OvNodeElements),
				.managerPartners = get(sites::OvManagerPartners),
			};
			if (error)
				return std::unexpected(*error);
			return layout;
		}

		// stock's power table and its range
		constexpr int MinLevel = -40;
		// grid coordinates past this make the cells bigger instead
		constexpr double MaxCoordinate = 1073741824.0;

		using InsertFn = double (*)(std::byte* manager, std::byte* element, double minRadius, double maxRadius, void* colliding);
		using OptimalBoxFn = double (*)(int* cell, const std::byte* element, double minRadius, double maxRadius);
		using CollectFn = void (*)(std::byte* manager, const std::byte* element, const std::byte* master, const std::byte* cell);
		using SubboxFn = void (*)(std::byte* manager, const std::byte* element, const std::byte* node);
		using GrowFn = void (*)(void* vector);
		using DestructorFn = void (*)(std::byte* element);

		/// IVP_U_Vector<T>
		struct IvpVector
		{
			std::uint16_t capacity;
			std::uint16_t count;
			std::uint32_t pad;
			void** elements;
		};

		struct State
		{
			VPhysicsBinary binary;
			Layout layout;
			std::vector<Detour> detours;
			InsertFn insert = nullptr;
			OptimalBoxFn optimalBox = nullptr;
			CollectFn collect = nullptr;
			SubboxFn subbox = nullptr;
			GrowFn grow = nullptr;
			DestructorFn destructor = nullptr;
			/// Far elements' centres. IVP runs on the game thread
			std::unordered_map<const std::byte*, math::Vector3d> centers;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T& At(const std::byte* base, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(const_cast<std::byte*>(base) + offset);
		}

		math::Vector3f FloatCenter(const State& state, const std::byte* element)
		{
			auto* center = &At<float>(element, state.layout.elementCenter);
			return {center[0], center[1], center[2]};
		}

		const math::Vector3d* FarCenter(const State& state, const std::byte* element)
		{
			// only far elements have one, and their float says so
			auto floats = FloatCenter(state, element);
			constexpr float Near = static_cast<float>(FarIvpDistance * 0.99);
			if (std::abs(floats.x) < Near && std::abs(floats.y) < Near && std::abs(floats.z) < Near)
				return nullptr;
			auto found = state.centers.find(element);
			return found == state.centers.end() ? nullptr : &found->second;
		}

		math::Vector3d CenterOf(const State& state, const std::byte* element)
		{
			if (auto* far = FarCenter(state, element))
				return *far;
			return math::Vector3d(FloatCenter(state, element));
		}

		const IvpVector& VectorAt(const std::byte* base, std::ptrdiff_t offset)
		{
			return At<IvpVector>(base, offset);
		}

		bool Overlap(const State& state, const std::byte* a, const math::Vector3d& center, const std::byte* b)
		{
			const auto& layout = state.layout;
			auto distance = CenterOf(state, a) - center;
			double reach = static_cast<double>(At<float>(a, layout.elementRadius)) + static_cast<double>(At<float>(b, layout.elementRadius));
			return math::LengthSqr(distance) <= reach * reach;
		}

		void AddPartner(State& state, std::byte* manager, void* element)
		{
			auto* partners = At<IvpVector*>(manager, state.layout.managerPartners);
			if (partners->count >= partners->capacity)
				state.grow(partners);
			partners->elements[partners->count++] = element;
		}

		void AddOverlapping(State& state, std::byte* manager, const std::byte* element, const math::Vector3d& center, const std::byte* node)
		{
			const auto& elements = VectorAt(node, state.layout.nodeElements);
			for (int i = elements.count - 1; i >= 0; --i)
			{
				auto* other = static_cast<const std::byte*>(elements.elements[i]);
				if (Overlap(state, other, center, element))
					AddPartner(state, manager, elements.elements[i]);
			}
		}

		void FarSubbox(State& state, std::byte* manager, const std::byte* element, const math::Vector3d& center, const std::byte* node)
		{
			AddOverlapping(state, manager, element, center, node);
			const auto& children = VectorAt(node, state.layout.nodeChildren);
			for (int i = children.count - 1; i >= 0; --i)
				FarSubbox(state, manager, element, center, static_cast<const std::byte*>(children.elements[i]));
		}

		/// box_overlaps_with_box: a against b scaled up by shift
		bool CellsOverlap(const int* a, const int* b, int shift)
		{
			for (int k = 0; k < 3; ++k)
			{
				if (!(a[k] + 2 > (b[k] << shift) && a[k] < ((b[k] + 2) << shift)))
					return false;
			}
			return true;
		}

		void FarCollect(State& state, std::byte* manager, const std::byte* element, const math::Vector3d& center, const std::byte* master,
			const std::byte* cell)
		{
			const auto& layout = state.layout;
			AddOverlapping(state, manager, element, center, master);

			auto* ourCell = reinterpret_cast<const int*>(cell);
			bool masterBigger = At<int>(master, layout.nodeSizeLevel) - 1 > At<int>(cell, layout.nodeSizeLevel);
			int shift = masterBigger ? At<int>(master, layout.nodeRasterLevel) - At<int>(cell, layout.nodeRasterLevel) - 1
									 : At<int>(cell, layout.nodeRasterLevel) - At<int>(master, layout.nodeRasterLevel) + 1;
			const auto& children = VectorAt(master, layout.nodeChildren);
			for (int i = 0; i < children.count; ++i)
			{
				auto* child = static_cast<const std::byte*>(children.elements[i]);
				if (child == cell)
					FarSubbox(state, manager, element, center, child);
				else if (masterBigger ? CellsOverlap(ourCell, reinterpret_cast<const int*>(child), shift)
									  : CellsOverlap(reinterpret_cast<const int*>(child), ourCell, shift))
					FarCollect(state, manager, element, center, child, cell);
			}
		}

		/// One axis of the cell at this raster: false if it's wider than the cell allows, or too far for int
		bool AxisFits(double center, double radius, double inverseRaster, int& low)
		{
			double from = std::floor((center - radius) * inverseRaster);
			double to = std::ceil((center + radius) * inverseRaster);
			if (std::abs(from) > MaxCoordinate || std::abs(to) > MaxCoordinate)
				return false;
			low = static_cast<int>(from);
			return to <= from + 2.0;
		}

		bool CellFits(const math::Vector3d& center, double radius, int level, BroadphaseCell& cell)
		{
			double inverseRaster = std::ldexp(1.0, -(level - 1));
			return AxisFits(center.x, radius, inverseRaster, cell.x) && AxisFits(center.y, radius, inverseRaster, cell.y) &&
				AxisFits(center.z, radius, inverseRaster, cell.z);
		}

		double InsertHook(std::byte* manager, std::byte* element, double minRadius, double maxRadius, void* colliding)
		{
			auto& state = Current();
			if (element)
			{
				// recheck_ov_element just set the float centre from the core's
				auto* object = At<std::byte*>(element, state.layout.elementObject);
				auto* core = object ? At<std::byte*>(object, state.binary.coreOffset) : nullptr;
				auto* position = core ? &At<double>(core, state.binary.coreOriginOffset) : nullptr;
				// a body flung to infinity has no cell: stock's goes on
				if (position && IsFarIvp(position) && std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]))
				{
					math::Vector3d center{position[0], position[1], position[2]};
					if (mirror::SameBits(mirror::Narrow(center), FloatCenter(state, element)))
						state.centers[element] = center;
					else
						state.centers.erase(element);
				}
				else
				{
					state.centers.erase(element);
				}
			}
			return state.insert(manager, element, minRadius, maxRadius, colliding);
		}

		double OptimalBoxHook(int* cell, const std::byte* element, double minRadius, double maxRadius)
		{
			auto& state = Current();
			auto* center = FarCenter(state, element);
			if (!center || !std::isfinite(minRadius) || !std::isfinite(maxRadius))
				return state.optimalBox(cell, element, minRadius, maxRadius);

			BroadphaseCell found;
			double used = OptimalCell(*center, minRadius, maxRadius, found);
			cell[0] = found.x;
			cell[1] = found.y;
			cell[2] = found.z;
			cell[3] = found.rasterLevel;
			cell[4] = found.sizeLevel;
			return used;
		}

		void CollectHook(std::byte* manager, const std::byte* element, const std::byte* master, const std::byte* cell)
		{
			auto& state = Current();
			auto* center = FarCenter(state, element);
			if (!center)
				return state.collect(manager, element, master, cell);
			FarCollect(state, manager, element, *center, master, cell);
		}

		void SubboxHook(std::byte* manager, const std::byte* element, const std::byte* node)
		{
			auto& state = Current();
			auto* center = FarCenter(state, element);
			if (!center)
				return state.subbox(manager, element, node);
			FarSubbox(state, manager, element, *center, node);
		}

		void DestructorHook(std::byte* element)
		{
			auto& state = Current();
			state.centers.erase(element);
			state.destructor(element);
		}
	}

#if !defined(_WIN32)
	// GCC's insert_ov_element keeps `this` in rdi across its call to calc_optimal_box (-fipa-ra: it knows the callee
	// leaves rdi alone), so the hook there runs behind a thunk that gives back every register but its result
	extern "C" [[gnu::used]] [[gnu::visibility("hidden")]] double gmx_vphysics_OptimalBoxHook(int* cell, const std::byte* element,
		double minRadius, double maxRadius)
	{
		return OptimalBoxHook(cell, element, minRadius, maxRadius);
	}

	extern "C" double gmx_vphysics_OptimalBoxThunk(int* cell, const std::byte* element, double minRadius, double maxRadius);
	GMX_VPHYSICS_PRESERVING_FLOAT_THUNK(gmx_vphysics_OptimalBoxThunk, gmx_vphysics_OptimalBoxHook);
#endif

	double OptimalCell(const math::Vector3d& center, double minRadius, double maxRadius, BroadphaseCell& cell)
	{
		// log2 of the cell size as stock takes it, from the double's exponent
		int exponent = static_cast<int>((std::bit_cast<std::uint64_t>(minRadius + minRadius) >> 52) & 0x7FF) - 1022;
		int level = std::max(exponent, MinLevel);
		while (!CellFits(center, minRadius, level, cell))
			++level;
		cell.rasterLevel = level - 1;
		cell.sizeLevel = level;
		if (minRadius >= maxRadius)
			return minRadius;

		// one level up, if the bigger sphere fits there
		BroadphaseCell bigger;
		if (!CellFits(center, maxRadius, level + 1, bigger))
			return minRadius;
		bigger.rasterLevel = level;
		bigger.sizeLevel = level + 1;
		cell = bigger;
		return maxRadius;
	}

	std::expected<BroadphaseSites, std::string> BroadphaseSites::Locate(const ModuleImage& image)
	{
		auto insert = sites::InsertOvElement.Resolve(image);
		if (!insert)
			return std::unexpected(insert.error());
		auto optimalBox = insert->Capture<std::uintptr_t>("optimalBox");
		if (!optimalBox)
			return std::unexpected(optimalBox.error());
		auto collect = sites::CollectPartners.Resolve(image);
		if (!collect)
			return std::unexpected(collect.error());
		auto insertsCollect = sites::InsertCollect.ResolveIn({reinterpret_cast<const std::byte*>(insert->Address()), FunctionReach});
		if (!insertsCollect)
			return std::unexpected(insertsCollect.error());
		if (insertsCollect->Capture<std::uintptr_t>("collect") != collect->Address())
			return std::unexpected("insert_ov_element doesn't collect its partners where expected");
		auto subbox = sites::CollectSubboxPartners.Resolve(image);
		if (!subbox)
			return std::unexpected(subbox.error());
		auto growCall = sites::CollectGrow.ResolveIn({reinterpret_cast<const std::byte*>(collect->Address()), FunctionReach});
		if (!growCall)
			return std::unexpected(growCall.error());
		auto grow = growCall->Capture<std::uintptr_t>("grow");
		if (!grow)
			return std::unexpected(grow.error());
		auto destructor = sites::OvElementDestructor.Resolve(image);
		if (!destructor)
			return std::unexpected(destructor.error());

		return BroadphaseSites{
			.insert = insert->Address(),
			.optimalBox = *optimalBox,
			.collect = collect->Address(),
			.collectSubbox = subbox->Address(),
			.growVector = *grow,
			.elementDestructor = destructor->Address(),
		};
	}

	std::expected<void, std::string> BroadphasePatch::Apply(const ModuleImage& image)
	{
		auto found = BroadphaseSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto layout = LoadLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto& state = Current();
		state.binary = *binary;
		state.layout = *layout;
		state.grow = reinterpret_cast<GrowFn>(found->growVector);

		struct Hook
		{
			std::uintptr_t target;
			void* replacement;
			void** original;
		};
		const Hook hooks[] = {
			{found->insert, reinterpret_cast<void*>(&InsertHook), reinterpret_cast<void**>(&state.insert)},
#if defined(_WIN32)
			{found->optimalBox, reinterpret_cast<void*>(&OptimalBoxHook), reinterpret_cast<void**>(&state.optimalBox)},
#else
			{found->optimalBox, reinterpret_cast<void*>(&gmx_vphysics_OptimalBoxThunk), reinterpret_cast<void**>(&state.optimalBox)},
#endif
			{found->collect, reinterpret_cast<void*>(&CollectHook), reinterpret_cast<void**>(&state.collect)},
			{found->collectSubbox, reinterpret_cast<void*>(&SubboxHook), reinterpret_cast<void**>(&state.subbox)},
			{found->elementDestructor, reinterpret_cast<void*>(&DestructorHook), reinterpret_cast<void**>(&state.destructor)},
		};
		for (const auto& hook : hooks)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(hook.target), hook.replacement);
			if (!detour)
			{
				state.detours.clear();
				return std::unexpected(detour.error());
			}
			*hook.original = detour->Original<void*>();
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
