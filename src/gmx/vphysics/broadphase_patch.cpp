#include "gmx/vphysics/broadphase_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/vphysics_binary.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <unordered_map>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// sub_18009ECB0 in 2026.09.17: if (!element) return 0, then calc_optimal_box
		constexpr const char* InsertPattern =
			"40 56 41 57 48 83 EC 38 4C 8B FA 48 8B F1 48 85 D2 75 0B 0F 57 C0 48 83 C4 38 41 5F 5E C3 48 89 5C 24 50 "
			"48 89 7C 24 60 4C 89 74 24 30 0F 29 74 24 20 E8";
		constexpr std::size_t InsertBoxCall = 50;
		// ...and at its end, with the partners vector set: collect_collision_partners(this, element, root, node)
		constexpr const char* InsertCollectPattern = "48 89 46 40 48 85 C0 74 ?? 4D 8B 06 4C 8B CF 49 8B D7 48 8B CE E8";

		// sub_18009E3D0: each element of the node against ours, as float centres (+0x20) and radii (+0x30)
		constexpr const char* CollectPattern =
			"48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 20 41 0F B7 70 32 49 8B D9 48 83 EE 01 "
			"49 8B E8 4C 8B F2 4C 8B F9 0F 88 ?? ?? ?? ?? 48 8B 45 38 4C 8B 24 F0 F3 41 0F 10 44 24 20";
		// ...the partner added: if (n >= size) increment_mem
		constexpr const char* CollectGrowPattern = "49 8B 7F 40 0F B7 07 66 39 47 02 72 08 48 8B CF E8";
		// sub_18009E630
		constexpr const char* SubboxPattern =
			"48 89 5C 24 18 55 56 41 56 48 83 EC 20 48 89 7C 24 40 49 8B E8 41 0F B7 78 32 48 8B F2 48 83 EF 01 "
			"4C 8B F1 0F 88 ?? ?? ?? ?? 4C 89 7C 24 48";
		// sub_18009DAE0: the vtable put back, then the hull manager let go
		constexpr const char* DestructorPattern =
			"48 89 6C 24 20 56 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 89 5C 24 30 48 89 01 48 8B F1 48 8B 49 18 33 ED";
		constexpr std::size_t FunctionReach = 0x300;

		// IVP_OV_Element
		constexpr std::ptrdiff_t ElementCenter = 0x20;
		constexpr std::ptrdiff_t ElementRadius = 0x30;
		constexpr std::ptrdiff_t ElementObject = 0x38;
		// IVP_OV_Node: its cell, then its child nodes and its elements as IVP_U_Vectors
		constexpr std::ptrdiff_t NodeRasterLevel = 0x0C;
		constexpr std::ptrdiff_t NodeSizeLevel = 0x10;
		constexpr std::ptrdiff_t NodeChildren = 0x20;
		constexpr std::ptrdiff_t NodeElements = 0x30;
		// IVP_OV_Tree_Manager::collision_partners
		constexpr std::ptrdiff_t ManagerPartners = 0x40;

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

		math::Vector3f FloatCenter(const std::byte* element)
		{
			auto* center = &At<float>(element, ElementCenter);
			return {center[0], center[1], center[2]};
		}

		const math::Vector3d* FarCenter(const State& state, const std::byte* element)
		{
			// only far elements have one, and their float says so
			auto floats = FloatCenter(element);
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
			return math::Vector3d(FloatCenter(element));
		}

		const IvpVector& VectorAt(const std::byte* base, std::ptrdiff_t offset)
		{
			return At<IvpVector>(base, offset);
		}

		bool Overlap(const State& state, const std::byte* a, const math::Vector3d& center, const std::byte* b)
		{
			auto distance = CenterOf(state, a) - center;
			double reach = static_cast<double>(At<float>(a, ElementRadius)) + static_cast<double>(At<float>(b, ElementRadius));
			return math::LengthSqr(distance) <= reach * reach;
		}

		void AddPartner(State& state, std::byte* manager, void* element)
		{
			auto* partners = At<IvpVector*>(manager, ManagerPartners);
			if (partners->count >= partners->capacity)
				state.grow(partners);
			partners->elements[partners->count++] = element;
		}

		void AddOverlapping(State& state, std::byte* manager, const std::byte* element, const math::Vector3d& center, const std::byte* node)
		{
			const auto& elements = VectorAt(node, NodeElements);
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
			const auto& children = VectorAt(node, NodeChildren);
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
			AddOverlapping(state, manager, element, center, master);

			auto* ourCell = reinterpret_cast<const int*>(cell);
			bool masterBigger = At<int>(master, NodeSizeLevel) - 1 > At<int>(cell, NodeSizeLevel);
			int shift = masterBigger ? At<int>(master, NodeRasterLevel) - At<int>(cell, NodeRasterLevel) - 1
									 : At<int>(cell, NodeRasterLevel) - At<int>(master, NodeRasterLevel) + 1;
			const auto& children = VectorAt(master, NodeChildren);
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
				auto* object = At<std::byte*>(element, ElementObject);
				auto* core = object ? At<std::byte*>(object, state.binary.coreOffset) : nullptr;
				auto* position = core ? &At<double>(core, state.binary.coreOriginOffset) : nullptr;
				if (position && IsFarIvp(position))
				{
					math::Vector3d center{position[0], position[1], position[2]};
					if (mirror::SameBits(mirror::Narrow(center), FloatCenter(element)))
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
			if (!center)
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

		std::expected<std::uintptr_t, std::string> FindUnique(const ModuleImage& image, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto offset = signature->FindUnique(image.code);
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));
			return reinterpret_cast<std::uintptr_t>(image.code.data()) + *offset;
		}

		std::expected<std::uintptr_t, std::string> CallIn(std::uintptr_t function, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto offset = signature->FindUnique({reinterpret_cast<const std::byte*>(function), FunctionReach});
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));
			return CallTarget(function + *offset + signature->Size() - 1);
		}
	}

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
		auto insert = FindUnique(image, InsertPattern, "IVP_OV_Tree_Manager::insert_ov_element");
		if (!insert)
			return std::unexpected(insert.error());
		auto optimalBox = CallTarget(*insert + InsertBoxCall);
		if (!optimalBox)
			return std::unexpected(optimalBox.error());
		auto collect = FindUnique(image, CollectPattern, "collect_collision_partners");
		if (!collect)
			return std::unexpected(collect.error());
		auto insertsCollect = CallIn(*insert, InsertCollectPattern, "insert_ov_element's partners");
		if (!insertsCollect)
			return std::unexpected(insertsCollect.error());
		if (*insertsCollect != *collect)
			return std::unexpected("insert_ov_element doesn't collect its partners where expected");
		auto subbox = FindUnique(image, SubboxPattern, "collect_subbox_collision_partners");
		if (!subbox)
			return std::unexpected(subbox.error());
		auto grow = CallIn(*collect, CollectGrowPattern, "the partners' increment_mem");
		if (!grow)
			return std::unexpected(grow.error());
		auto destructor = FindUnique(image, DestructorPattern, "~IVP_OV_Element");
		if (!destructor)
			return std::unexpected(destructor.error());

		return BroadphaseSites{
			.insert = *insert,
			.optimalBox = *optimalBox,
			.collect = *collect,
			.collectSubbox = *subbox,
			.growVector = *grow,
			.elementDestructor = *destructor,
		};
	}

	std::expected<void, std::string> BroadphasePatch::Apply(const ModuleImage& image)
	{
		auto sites = BroadphaseSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		auto& state = Current();
		state.binary = *binary;
		state.grow = reinterpret_cast<GrowFn>(sites->growVector);

		struct Hook
		{
			std::uintptr_t target;
			void* replacement;
			void** original;
		};
		const Hook hooks[] = {
			{sites->insert, reinterpret_cast<void*>(&InsertHook), reinterpret_cast<void**>(&state.insert)},
			{sites->optimalBox, reinterpret_cast<void*>(&OptimalBoxHook), reinterpret_cast<void**>(&state.optimalBox)},
			{sites->collect, reinterpret_cast<void*>(&CollectHook), reinterpret_cast<void**>(&state.collect)},
			{sites->collectSubbox, reinterpret_cast<void*>(&SubboxHook), reinterpret_cast<void**>(&state.subbox)},
			{sites->elementDestructor, reinterpret_cast<void*>(&DestructorHook), reinterpret_cast<void**>(&state.destructor)},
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
