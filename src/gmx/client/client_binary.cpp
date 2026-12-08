#include "gmx/client/client_binary.h"

#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"

#include <cstring>
#include <format>
#include <optional>
#include <string_view>
#include <vector>

namespace gmx::client
{
	namespace
	{
		constexpr int FrameStageNotifySlot = 35;
		constexpr const char* FrameStageNotifyPattern = "48 83 EC 28 89 15 ?? ?? ?? ?? 83 FA 06";
		constexpr int LevelInitPreEntitySlot = 5;
		constexpr const char* LevelInitPreEntityPattern = "40 53 48 83 EC 40 80 3D ?? ?? ?? ?? 00 48 8B DA";
		/// client.dll 0x180208740 in 2026.09.17: returns at once unless the level-initialised flag LevelInitPreEntity checks
		/// is set, then clears it
		constexpr int LevelShutdownSlot = 7;
		constexpr const char* LevelShutdownPattern = "40 57 48 83 EC 20 80 3D ?? ?? ?? ?? 00 48 8B F9 0F 84";

		// Entity:SetLocalPos: GetEntity(1), GetVector(2), then SetLocalOrigin(entity, vector)
		constexpr const char* SetLocalPosCallPattern = "B9 02 00 00 00 E8 ?? ?? ?? ?? 48 8B D0 48 8B CB E8";
		constexpr std::size_t SetLocalOriginCall = 16;
		// compares m_vecOrigin first
		constexpr const char* SetLocalOriginPattern = "48 89 5C 24 08 57 48 83 EC 20 F3 0F 10 81";
		constexpr std::size_t LocalOriginDisplacement = 14;

		// LocalPlayer's registration: its name, then its function
		constexpr const char* RegisteredFunctionPattern = "48 8D 0D ?? ?? ?? ?? 48 89 0D";
		// LocalPlayer(): the lua interface's check, then C_BasePlayer::GetLocalPlayer
		constexpr const char* LocalPlayerCallPattern = "FF 90 90 01 00 00 E8";

		// GetAbsOrigin: Lua's m_RenderOrigin if it's set, else CalcAbsolutePosition and m_vecAbsOrigin
		constexpr int GetAbsOriginVirtual = 9;
		constexpr const char* GetAbsOriginPattern =
			"40 53 48 83 EC 20 80 B9 ?? ?? ?? ?? 00 48 8B D9 74 ?? 48 8D 81 ?? ?? ?? ?? 48 83 C4 20 5B C3 E8 ?? ?? ?? ?? 48 8D 83";
		constexpr std::size_t RenderOriginSetDisplacement = 8;
		constexpr std::size_t RenderOriginDisplacement = 21;
		constexpr std::size_t CalcAbsoluteCall = 31;
		constexpr std::size_t AbsOriginDisplacement = 39;
		// C_BaseEntity::InitPredictable: once, m_pOriginalData and then the m_pIntermediateData[] it allocates
		constexpr const char* PredictionDataPattern =
			"48 83 BB ?? ?? ?? ?? 00 0F 85 ?? ?? ?? ?? 48 8B 03 B2 01 48 8B CB FF 90 ?? ?? ?? ?? 33 FF 48 39 BB";
		constexpr std::size_t OriginalDataDisplacement = 3;
		constexpr const char* IntermediateDataPattern = "48 8D B3";
		// Entity:SetPos: GetVector(2), then the vector against the coordinate limit times 8
		constexpr const char* CoordinateLimitPattern = "E8 ?? ?? ?? ?? F3 0F 10 05 ?? ?? ?? ?? 48 8B D8 F3 0F 59 05";
		constexpr std::size_t CoordinateLimitDisplacement = 9;

		// physenv.GetGravity: the client's physenv, then its GetGravity
		constexpr const char* PhysicsGravityPattern =
			"48 83 EC 38 48 8B D1 48 8B 49 78 48 8B 01 FF 90 90 01 00 00 48 8B 0D ?? ?? ?? ?? 48 85 C9 75 ?? 33 C0";
		constexpr std::size_t PhysicsGlobalDisplacement = 23;

		// the same as the server's
		constexpr const char* InitLuaClassesPattern =
			"48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 89 5C 24 30 48 89 6C 24 38 33 ED "
			"48 89 74 24 40 48 89 7C 24 48 4C 89 74 24 20 44 8B F5 39 68 10 0F 8E ?? ?? ?? ?? 0F 1F 44 00 00 "
			"48 8B 00 41 8B CE 48 8B 3C C8 48 8B 0D";
		// IClientRenderable's place in C_BaseAnimating, and its SetupBones (in 2026.09.17, client.dll 0x1801a4e80)
		constexpr std::uint32_t RenderableBase = 8;
		constexpr int SetupBonesSlot = 16;
		constexpr const char* SetupBonesPattern = "44 89 44 24 18 48 89 54 24 10 B8";
		// the bones copied out at the end: the cache's count against nMaxBones, then its matrices
		constexpr const char* CopyBonesPattern = "48 85 FF 74 ?? 4D 63 86 ?? ?? ?? ?? 45 3B E0 0F 8C ?? ?? ?? ?? 49 8B 96";
		constexpr std::size_t BoneCountDisplacement = 8;
		constexpr std::size_t BoneCacheDisplacement = 24;
		// new CIKContext for a model with IK chains, into m_pIk
		constexpr const char* IkPattern = "B9 ?? ?? 00 00 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B C8 E8 ?? ?? ?? ?? 49 89 86";
		constexpr std::size_t IkDisplacement = 26;
		constexpr std::size_t SetupBonesLength = 0x1000;

		// Entity:SetRenderClipPlane (client.dll 0x18012adc0 in 2026.09.17): the normal from GetVector(2) copied in, then
		// the distance from GetNumber(3)
		constexpr const char* ClipNormalPattern = "BA 03 00 00 00 8B 08 89 8B ?? ?? ?? ?? 8B 48 04 89 8B";
		constexpr std::size_t ClipNormalDisplacement = 9;
		constexpr const char* ClipDistancePattern = "F3 0F 11 8B";
		constexpr std::size_t ClipDistanceDisplacement = 4;

		// cam.GetModelMatrix (0x1800bcc20): materials->GetRenderContext(), then GetMatrix(MATERIAL_MODEL, out)
		constexpr const char* RenderContextPattern = "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 ?? ?? ?? ?? 48 8B D8";
		constexpr std::size_t MaterialSystemDisplacement = 3;
		constexpr std::size_t RenderContextSlotDisplacement = 12;
		constexpr const char* GetMatrixPattern = "BA 0A 00 00 00 48 8B CB FF 90";
		constexpr std::size_t GetMatrixSlotDisplacement = 10;

		// CEffectData:SetOrigin and SetStart (0x180131a20, 0x180131ba0): GetVector(2), copied into the data
		constexpr const char* EffectVectorPattern = "B9 02 00 00 00 E8 ?? ?? ?? ?? 8B 08 89 4B ?? 8B 48 04 89 4B ?? 8B 40 08 89 43";
		constexpr const char* EffectOriginPattern = "B9 02 00 00 00 E8 ?? ?? ?? ?? 8B 08 89 0B 8B 48 04 89 4B 04 8B 40 08 89 43 08";
		constexpr std::size_t EffectVectorDisplacement = 14;

		// C_BaseEntity::EyePosition (0x18016f900 in 2026.09.17): GetViewOffset(), then GetAbsOrigin() added to it
		constexpr int EyePositionVirtual = 141;
		constexpr const char* EyePositionPattern =
			"48 8B 01 48 8B F2 48 8B D9 FF 90 ?? ?? ?? ?? 4C 8B 03 48 8B CB 48 8B F8 41 FF 50 48 F3 0F 10 07";
		constexpr std::size_t ViewOffsetSlotDisplacement = 11;
		// GetViewOffset: lea rax, [rcx + m_vecViewOffset]; ret
		constexpr const char* GetViewOffsetPattern = "48 8D 81 ?? ?? ?? ?? C3";
		constexpr std::size_t ViewOffsetDisplacement = 3;

		// CalcAbsolutePosition: the move parent's handle, against INVALID_EHANDLE_INDEX
		constexpr const char* MoveParentPattern = "41 8B 86 ?? ?? ?? ?? 83 F8 FF";
		constexpr std::size_t MoveParentDisplacement = 3;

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

		std::expected<std::size_t, std::string> FindIn(std::uintptr_t start, std::size_t length, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(signature.error());
			auto found = signature->FindUnique({reinterpret_cast<const std::byte*>(start), length});
			if (!found)
				return std::unexpected(std::format("{}: {}", what, found.error()));
			return *found;
		}

		bool StartsWith(std::uintptr_t function, const char* pattern)
		{
			auto signature = Signature::Parse(pattern);
			return signature && signature->MatchesStartOf({reinterpret_cast<const std::byte*>(function), 0x80});
		}

		std::expected<void, std::string> FindSetLocalOrigin(const ModuleImage& image, ClientBinary& binary)
		{
			for (auto function : BindingsNamed(image, "SetLocalPos"))
			{
				if (!InCode(image, function))
					continue;
				auto at = FindIn(function, 0x100, SetLocalPosCallPattern, "Entity:SetLocalPos");
				if (!at)
					continue;
				auto target = CallTarget(function + *at + SetLocalOriginCall);
				if (!target || !StartsWith(*target, SetLocalOriginPattern))
					continue;
				binary.setLocalOrigin = *target;
				binary.localOrigin = ReadAt<std::int32_t>(*target + LocalOriginDisplacement);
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
			auto at = FindIn(*registration + 7, 0x40, RegisteredFunctionPattern, "LocalPlayer's function");
			if (!at)
				return std::unexpected(at.error());
			auto function = RelativeTarget(*registration + 7 + *at + 3);
			auto call = FindIn(function, 0x40, LocalPlayerCallPattern, "LocalPlayer()");
			if (!call)
				return std::unexpected(call.error());
			auto target = CallTarget(function + *call + Signature::Parse(LocalPlayerCallPattern)->Size() - 1);
			if (!target)
				return std::unexpected(target.error());
			binary.getLocalPlayer = *target;
			return {};
		}

		std::expected<void, std::string> FindEntityLayout(const ModuleImage& image, ClientBinary& binary)
		{
			auto vtable = platform::FindVTable(image, "C_BaseEntity");
			if (!vtable)
				return std::unexpected(vtable.error());
			auto getAbsOrigin = (*vtable)[GetAbsOriginVirtual];
			if (!StartsWith(getAbsOrigin, GetAbsOriginPattern))
				return std::unexpected("C_BaseEntity::GetAbsOrigin doesn't look as expected");
			binary.renderOriginSet = ReadAt<std::int32_t>(getAbsOrigin + RenderOriginSetDisplacement);
			binary.renderOrigin = ReadAt<std::int32_t>(getAbsOrigin + RenderOriginDisplacement);
			binary.absOrigin = ReadAt<std::int32_t>(getAbsOrigin + AbsOriginDisplacement);
			auto calcAbsolute = CallTarget(getAbsOrigin + CalcAbsoluteCall);
			if (!calcAbsolute)
				return std::unexpected(calcAbsolute.error());
			auto parent = FindIn(*calcAbsolute, 0x120, MoveParentPattern, "C_BaseEntity::CalcAbsolutePosition");
			if (!parent)
				return std::unexpected(parent.error());
			binary.moveParent = ReadAt<std::int32_t>(*calcAbsolute + *parent + MoveParentDisplacement);

			auto eye = FindIn((*vtable)[EyePositionVirtual], 0x40, EyePositionPattern, "C_BaseEntity::EyePosition");
			if (!eye)
				return std::unexpected(eye.error());
			int viewOffsetSlot = ReadAt<std::int32_t>((*vtable)[EyePositionVirtual] + *eye + ViewOffsetSlotDisplacement) / 8;
			auto getViewOffset = (*vtable)[viewOffsetSlot];
			if (!StartsWith(getViewOffset, GetViewOffsetPattern))
				return std::unexpected("C_BaseEntity::GetViewOffset doesn't look as expected");
			binary.viewOffset = ReadAt<std::int32_t>(getViewOffset + ViewOffsetDisplacement);
			return {};
		}

		/// SetupBones works from the renderable, so its offsets are taken back to the entity
		std::expected<void, std::string> FindBoneSetup(const ModuleImage& image, ClientBinary& binary)
		{
			auto vtable = platform::FindVTable(image, "C_BaseAnimating", RenderableBase);
			if (!vtable)
				return std::unexpected(vtable.error());
			auto function = (*vtable)[SetupBonesSlot];
			if (!StartsWith(function, SetupBonesPattern))
				return std::unexpected("C_BaseAnimating::SetupBones doesn't look as expected");
			auto copy = FindIn(function, SetupBonesLength, CopyBonesPattern, "C_BaseAnimating::SetupBones");
			if (!copy)
				return std::unexpected(copy.error());
			auto ik = FindIn(function, SetupBonesLength, IkPattern, "C_BaseAnimating::SetupBones");
			if (!ik)
				return std::unexpected(ik.error());
			binary.setupBones = function;
			binary.renderable = RenderableBase;
			binary.boneCount = RenderableBase + ReadAt<std::int32_t>(function + *copy + BoneCountDisplacement);
			binary.boneCache = RenderableBase + ReadAt<std::int32_t>(function + *copy + BoneCacheDisplacement);
			binary.ik = RenderableBase + ReadAt<std::int32_t>(function + *ik + IkDisplacement);
			return {};
		}
	}

	std::expected<void, std::string> FindRenderClipPlane(const ModuleImage& image, ClientBinary& binary)
	{
		for (auto function : BindingsNamed(image, "SetRenderClipPlane"))
		{
			if (!InCode(image, function))
				continue;
			auto normal = FindIn(function, 0x80, ClipNormalPattern, "Entity:SetRenderClipPlane");
			auto distance = FindIn(function, 0x80, ClipDistancePattern, "Entity:SetRenderClipPlane");
			if (!normal || !distance)
				continue;
			binary.renderClipNormal = ReadAt<std::int32_t>(function + *normal + ClipNormalDisplacement);
			binary.renderClipDistance = ReadAt<std::int32_t>(function + *distance + ClipDistanceDisplacement);
			return {};
		}
		return std::unexpected("no render clip plane behind Entity:SetRenderClipPlane");
	}

	std::expected<void, std::string> FindEffectData(const ModuleImage& image, ClientBinary& binary)
	{
		bool origin = false;
		for (auto function : BindingsNamed(image, "SetOrigin"))
		{
			if (InCode(image, function) && FindIn(function, 0x80, EffectOriginPattern, "CEffectData:SetOrigin"))
				origin = true;
		}
		std::optional<std::ptrdiff_t> start;
		for (auto function : BindingsNamed(image, "SetStart"))
		{
			if (!InCode(image, function))
				continue;
			if (auto at = FindIn(function, 0x80, EffectVectorPattern, "CEffectData:SetStart"))
				start = ReadAt<std::int8_t>(function + *at + EffectVectorDisplacement);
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
			auto context = FindIn(function, 0x80, RenderContextPattern, "cam.GetModelMatrix");
			auto matrix = FindIn(function, 0x80, GetMatrixPattern, "cam.GetModelMatrix");
			if (!context || !matrix)
				continue;
			binary.materialSystemGlobal = RelativeTarget(function + *context + MaterialSystemDisplacement);
			binary.getRenderContextSlot = ReadAt<std::int32_t>(function + *context + RenderContextSlotDisplacement) / 8;
			binary.getMatrixSlot = ReadAt<std::int32_t>(function + *matrix + GetMatrixSlotDisplacement) / 8;
			return {};
		}
		return std::unexpected("no render context behind cam.GetModelMatrix");
	}

	std::expected<void, std::string> FindPredictionData(const ModuleImage& image, ClientBinary& binary)
	{
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		auto at = FindIn(code, image.code.size(), PredictionDataPattern, "C_BaseEntity::InitPredictable");
		if (!at)
			return std::unexpected(at.error());
		auto function = code + *at;
		binary.originalData = ReadAt<std::int32_t>(function + OriginalDataDisplacement);
		auto signature = Signature::Parse(IntermediateDataPattern);
		auto arrays = signature->FindAll({reinterpret_cast<const std::byte*>(function), 0x100});
		if (arrays.empty())
			return std::unexpected("no m_pIntermediateData in C_BaseEntity::InitPredictable");
		binary.intermediateData = ReadAt<std::int32_t>(function + arrays.front() + 3);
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
		auto client = platform::FindVTable(image, "CHLClient");
		if (!client)
			return std::unexpected(client.error());
		binary.frameStageNotify = (*client)[FrameStageNotifySlot];
		if (!StartsWith(binary.frameStageNotify, FrameStageNotifyPattern))
			return std::unexpected("CHLClient::FrameStageNotify doesn't look as expected");
		binary.levelInitPreEntity = (*client)[LevelInitPreEntitySlot];
		if (!StartsWith(binary.levelInitPreEntity, LevelInitPreEntityPattern))
			return std::unexpected("CHLClient::LevelInitPreEntity doesn't look as expected");
		binary.levelShutdown = (*client)[LevelShutdownSlot];
		if (!StartsWith(binary.levelShutdown, LevelShutdownPattern))
			return std::unexpected("CHLClient::LevelShutdown doesn't look as expected");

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

		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		auto init = FindIn(code, image.code.size(), InitLuaClassesPattern, "InitLuaClasses");
		if (!init)
			return std::unexpected(init.error());
		binary.initLuaClasses = code + *init;
		binary.luaInterfaceGlobal = RelativeTarget(binary.initLuaClasses + Signature::Parse(InitLuaClassesPattern)->Size());

		for (auto function : BindingsNamed(image, "SetPos"))
		{
			if (!InCode(image, function))
				continue;
			auto signature = Signature::Parse(CoordinateLimitPattern);
			auto found = signature->FindAll({reinterpret_cast<const std::byte*>(function), 0x100});
			if (found.size() == 1)
			{
				binary.coordinateLimit = RelativeTarget(function + found.front() + CoordinateLimitDisplacement);
				break;
			}
		}
		if (!binary.coordinateLimit)
			return std::unexpected("no coordinate limit behind Entity:SetPos");

		for (auto function : BindingsNamed(image, "GetGravity"))
		{
			if (InCode(image, function) && StartsWith(function, PhysicsGravityPattern))
				binary.physicsEnvironmentGlobal = RelativeTarget(function + PhysicsGlobalDisplacement);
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
