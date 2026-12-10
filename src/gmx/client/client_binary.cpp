#include "gmx/client/client_binary.h"

#include "gmx/client/client_binary_sites.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"

#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace gmx::client
{
	namespace
	{
		/// How far into a function what's in it is looked for
		constexpr std::size_t SetupBonesLength = 0x1000;

		std::string_view ImageText(const ModuleImage& image)
		{
			return {reinterpret_cast<const char*>(image.image.data()), image.image.size()};
		}

		/// A NUL-terminated name in the image, standing alone
		std::optional<std::uintptr_t> FindName(const ModuleImage& image, std::string_view name)
		{
			auto text = ImageText(image);
			std::string needle(name);
			needle.push_back('\0');
			for (auto at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + 1))
			{
				if (at > 0 && text[at - 1] == '\0')
					return image.base + at;
			}
			return std::nullopt;
		}

		/// Lua binding tables: { name, help, function }
		std::vector<std::uintptr_t> BindingsNamed(const ModuleImage& image, std::string_view name)
		{
			std::vector<std::uintptr_t> functions;
			auto address = FindName(image, name);
			if (!address)
				return functions;
			const auto* words = reinterpret_cast<const std::uintptr_t*>(image.image.data());
			auto count = image.image.size() / sizeof(std::uintptr_t);
			for (std::size_t i = 0; i + 2 < count; ++i)
			{
				if (words[i] == *address)
					functions.push_back(words[i + 2]);
			}
			return functions;
		}

		bool InCode(const ModuleImage& image, std::uintptr_t address)
		{
			auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
			return address >= code && address < code + image.code.size();
		}

		/// The code that takes the address of target with a rip-relative lea
		std::optional<std::uintptr_t> LeaOf(const ModuleImage& image, std::uintptr_t target)
		{
			const auto* code = reinterpret_cast<const std::uint8_t*>(image.code.data());
			auto base = reinterpret_cast<std::uintptr_t>(image.code.data());
			for (std::size_t at = 0; at + 7 <= image.code.size(); ++at)
			{
				if ((code[at] != 0x48 && code[at] != 0x4C) || code[at + 1] != 0x8D || (code[at + 2] & 0xC7) != 0x05)
					continue;
				std::int32_t displacement;
				std::memcpy(&displacement, code + at + 3, sizeof(displacement));
				if (base + at + 7 + displacement == target)
					return base + at;
			}
			return std::nullopt;
		}

		std::span<const std::byte> BytesAt(std::uintptr_t start, std::size_t length)
		{
			return {reinterpret_cast<const std::byte*>(start), length};
		}

		/// A capture's value, or the site's error
		template <class T>
		std::expected<T, std::string> Read(const std::expected<Found, std::string>& found, std::string_view name)
		{
			if (!found)
				return std::unexpected(found.error());
			return found->Capture<T>(name);
		}

		std::expected<void, std::string> FindSetLocalOrigin(const ModuleImage& image, ClientBinary& binary)
		{
			for (auto function : BindingsNamed(image, "SetLocalPos"))
			{
				if (!InCode(image, function))
					continue;
				auto target = Read<std::uintptr_t>(sites::SetLocalPosCall.ResolveIn(BytesAt(function, 0x100)), "setLocalOrigin");
				if (!target)
					continue;
				auto origin = Read<std::ptrdiff_t>(sites::SetLocalOrigin.ResolveAt(*target), "localOrigin");
				if (!origin)
					continue;
				binary.setLocalOrigin = *target;
				binary.localOrigin = *origin;
				return {};
			}
			return std::unexpected("no C_BaseEntity::SetLocalOrigin behind Entity:SetLocalPos");
		}

		std::expected<void, std::string> FindLocalPlayer(const ModuleImage& image, ClientBinary& binary)
		{
			auto name = FindName(image, "LocalPlayer");
			if (!name)
				return std::unexpected("no LocalPlayer name");
			auto registration = LeaOf(image, *name);
			if (!registration)
				return std::unexpected("no LocalPlayer registration");
			auto function = Read<std::uintptr_t>(sites::LocalPlayerRegistration.ResolveIn(BytesAt(*registration + 7, 0x40)), "function");
			if (!function)
				return std::unexpected(function.error());
			auto target = Read<std::uintptr_t>(sites::LocalPlayerCall.ResolveIn(BytesAt(*function, 0x40)), "getLocalPlayer");
			if (!target)
				return std::unexpected(target.error());
			binary.getLocalPlayer = *target;
			return {};
		}

		std::expected<void, std::string> FindEntityLayout(const ModuleImage& image, ClientBinary& binary)
		{
			auto getAbsOrigin = sites::GetAbsOrigin.Resolve(image);
			if (!getAbsOrigin)
				return std::unexpected(getAbsOrigin.error());
			auto renderOriginSet = getAbsOrigin->Capture<std::ptrdiff_t>("renderOriginSet");
			auto renderOrigin = getAbsOrigin->Capture<std::ptrdiff_t>("renderOrigin");
			auto absOrigin = getAbsOrigin->Capture<std::ptrdiff_t>("absOrigin");
			auto calcAbsolute = getAbsOrigin->Capture<std::uintptr_t>("calcAbsolute");
			if (!renderOriginSet || !renderOrigin || !absOrigin || !calcAbsolute)
				return std::unexpected("C_BaseEntity::GetAbsOrigin: a capture is missing");
			binary.renderOriginSet = *renderOriginSet;
			binary.renderOrigin = *renderOrigin;
			binary.absOrigin = *absOrigin;
			auto parent = Read<std::ptrdiff_t>(sites::MoveParent.ResolveIn(BytesAt(*calcAbsolute, 0x120)), "moveParent");
			if (!parent)
				return std::unexpected(parent.error());
			binary.moveParent = *parent;

			auto eyePosition = sites::EyePosition.Resolve(image);
			if (!eyePosition)
				return std::unexpected(eyePosition.error());
			auto eye = sites::EyePositionViewOffset.ResolveIn(BytesAt(eyePosition->Address(), 0x40));
			auto slotOffset = Read<std::int32_t>(eye, "viewOffsetSlot");
			if (!slotOffset)
				return std::unexpected(slotOffset.error());
			auto vtable = platform::FindVTable(image, "C_BaseEntity");
			if (!vtable)
				return std::unexpected(vtable.error());
			auto viewOffset = Read<std::ptrdiff_t>(sites::GetViewOffset.ResolveAt((*vtable)[*slotOffset / 8]), "viewOffset");
			if (!viewOffset)
				return std::unexpected(viewOffset.error());
			binary.viewOffset = *viewOffset;
			return {};
		}

		/// SetupBones works from the renderable, so its offsets are taken back to the entity
		std::expected<void, std::string> FindBoneSetup(const ModuleImage& image, ClientBinary& binary)
		{
			constexpr auto RenderableBase = sites::AnimatingRenderableBase;
			auto function = sites::SetupBones.Resolve(image);
			if (!function)
				return std::unexpected(function.error());
			auto copy = sites::SetupBonesCopy.ResolveIn(BytesAt(function->Address(), SetupBonesLength));
			if (!copy)
				return std::unexpected(copy.error());
			auto ik = Read<std::ptrdiff_t>(sites::SetupBonesIk.ResolveIn(BytesAt(function->Address(), SetupBonesLength)), "ik");
			if (!ik)
				return std::unexpected(ik.error());
			auto boneCount = copy->Capture<std::ptrdiff_t>("boneCount");
			auto boneCache = copy->Capture<std::ptrdiff_t>("boneCache");
			if (!boneCount || !boneCache)
				return std::unexpected(!boneCount ? boneCount.error() : boneCache.error());
			binary.setupBones = function->Address();
			binary.renderable = RenderableBase;
			binary.boneCount = RenderableBase + *boneCount;
			binary.boneCache = RenderableBase + *boneCache;
			binary.ik = RenderableBase + *ik;
			return {};
		}
	}

	std::expected<void, std::string> FindRenderClipPlane(const ModuleImage& image, ClientBinary& binary)
	{
		for (auto function : BindingsNamed(image, "SetRenderClipPlane"))
		{
			if (!InCode(image, function))
				continue;
			auto normal = Read<std::ptrdiff_t>(sites::ClipNormal.ResolveIn(BytesAt(function, 0x80)), "normal");
			auto distance = Read<std::ptrdiff_t>(sites::ClipDistance.ResolveIn(BytesAt(function, 0x80)), "distance");
			if (!normal || !distance)
				continue;
			binary.renderClipNormal = *normal;
			binary.renderClipDistance = *distance;
			return {};
		}
		return std::unexpected("no render clip plane behind Entity:SetRenderClipPlane");
	}

	std::expected<void, std::string> FindEffectData(const ModuleImage& image, ClientBinary& binary)
	{
		bool origin = false;
		for (auto function : BindingsNamed(image, "SetOrigin"))
		{
			if (InCode(image, function) && sites::EffectDataOrigin.ResolveIn(BytesAt(function, 0x80)))
				origin = true;
		}
		std::optional<std::ptrdiff_t> start;
		for (auto function : BindingsNamed(image, "SetStart"))
		{
			if (!InCode(image, function))
				continue;
			if (auto at = Read<std::ptrdiff_t>(sites::EffectDataStart.ResolveIn(BytesAt(function, 0x80)), "start"))
				start = *at;
		}
		if (!origin || !start)
			return std::unexpected("no CEffectData behind its SetOrigin and SetStart");
		binary.effectOrigin = 0;
		binary.effectStart = *start;
		return {};
	}

	std::expected<void, std::string> FindRenderContext(const ModuleImage& image, ClientBinary& binary)
	{
		for (auto function : BindingsNamed(image, "GetModelMatrix"))
		{
			if (!InCode(image, function))
				continue;
			auto context = sites::ModelMatrixRenderContext.ResolveIn(BytesAt(function, 0x80));
			auto matrix = Read<std::int32_t>(sites::ModelMatrixGetMatrix.ResolveIn(BytesAt(function, 0x80)), "getMatrix");
			if (!context || !matrix)
				continue;
			auto materials = context->Capture<std::uintptr_t>("materials");
			auto getRenderContext = context->Capture<std::int32_t>("getRenderContext");
			if (!materials || !getRenderContext)
				continue;
			binary.materialSystemGlobal = *materials;
			binary.getRenderContextSlot = *getRenderContext / 8;
			binary.getMatrixSlot = *matrix / 8;
			return {};
		}
		return std::unexpected("no render context behind cam.GetModelMatrix");
	}

	std::expected<void, std::string> FindPredictionData(const ModuleImage& image, ClientBinary& binary)
	{
		auto found = sites::PredictionData.Resolve(image);
		if (!found)
			return std::unexpected(found.error());
		auto originalData = found->Capture<std::ptrdiff_t>("originalData");
		if (!originalData)
			return std::unexpected(originalData.error());
		binary.originalData = *originalData;
		auto pattern = sites::IntermediateData.Get();
		if (!pattern)
			return std::unexpected(pattern.error());
		auto signature = Signature::Parse(*pattern);
		if (!signature)
			return std::unexpected(signature.error());
		auto arrays = signature->FindAll(BytesAt(found->Address(), 0x100));
		if (arrays.empty())
			return std::unexpected("no m_pIntermediateData in C_BaseEntity::InitPredictable");
		auto intermediateData = signature->Read(found->Address() + arrays.front(), "intermediateData");
		if (!intermediateData)
			return std::unexpected(intermediateData.error());
		binary.intermediateData = *intermediateData;
		return {};
	}

	std::expected<ClientBinary, std::string> ClientBinary::Shared(const ModuleImage& image)
	{
		static const auto found = Find(image);
		return found;
	}

	std::expected<void*, std::string> EntityList(const ModuleImage& image)
	{
		constexpr const char* Interface = "VClientEntityList003";
		using CreateInterfaceFn = void* (*)(const char* name, int* code);
		auto* create = reinterpret_cast<CreateInterfaceFn>(platform::FindExport(image, "CreateInterface"));
		if (!create)
			return std::unexpected("client.dll doesn't export CreateInterface");
		if (auto* list = create(Interface, nullptr))
			return list;
		return std::unexpected(std::format("no {}", Interface));
	}

	std::expected<ClientBinary, std::string> ClientBinary::Find(const ModuleImage& image)
	{
		ClientBinary binary;
		for (auto [site, out] : {
				 std::pair{&sites::FrameStageNotify, &binary.frameStageNotify},
				 std::pair{&sites::LevelInitPreEntity, &binary.levelInitPreEntity},
				 std::pair{&sites::LevelShutdown, &binary.levelShutdown},
			 })
		{
			auto function = site->Resolve(image);
			if (!function)
				return std::unexpected(function.error());
			*out = function->Address();
		}

		if (auto found = FindSetLocalOrigin(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindLocalPlayer(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindEntityLayout(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindPredictionData(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindBoneSetup(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindRenderClipPlane(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindRenderContext(image, binary); !found)
			return std::unexpected(found.error());
		if (auto found = FindEffectData(image, binary); !found)
			return std::unexpected(found.error());

		auto init = sites::InitLuaClasses.Resolve(image);
		if (!init)
			return std::unexpected(init.error());
		auto lua = init->Capture<std::uintptr_t>("lua");
		if (!lua)
			return std::unexpected(lua.error());
		binary.initLuaClasses = init->Address();
		binary.luaInterfaceGlobal = *lua;

		for (auto function : BindingsNamed(image, "SetPos"))
		{
			if (!InCode(image, function))
				continue;
			if (auto limit = Read<std::uintptr_t>(sites::CoordinateLimit.ResolveIn(BytesAt(function, 0x100)), "limit"))
			{
				binary.coordinateLimit = *limit;
				break;
			}
		}
		if (!binary.coordinateLimit)
			return std::unexpected("no coordinate limit behind Entity:SetPos");

		for (auto function : BindingsNamed(image, "GetGravity"))
		{
			if (!InCode(image, function))
				continue;
			if (auto physenv = Read<std::uintptr_t>(sites::PhysicsGravity.ResolveAt(function), "physenv"))
				binary.physicsEnvironmentGlobal = *physenv;
		}
		if (!binary.physicsEnvironmentGlobal)
			return std::unexpected("no physenv behind physenv.GetGravity");

		auto history = platform::FindVTable(image, "?$CInterpolatedVar@VVector@@");
		if (!history)
			return std::unexpected(history.error());
		binary.vectorHistoryVTable = *history;

		return binary;
	}
}
