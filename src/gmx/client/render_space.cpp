#include "gmx/client/render_space.h"

#include <array>
#include <cstdint>
#include <cstring>

namespace gmx::client
{
	namespace
	{
		using Matrix = std::array<float, 16>;
		using GetRenderContextFn = void* (*)(void* materials);
		using RenderContextFn = void (*)(void* context);
		using GetMatrixFn = void (*)(void* context, int mode, Matrix* out);

		const ClientBinary* binary_ = nullptr;
		ClientBinary stored_;

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}

		// IMatRenderContext. The queued context (CMatQueuedRenderContext, materialsystem.dll vtable at rva 0xafff8 in
		// 2026.09.17) answers from its own copy of what the client set: GetFogMode 0x180031860, GetFogColor 0x180031800,
		// GetFogDistances 0x180031820, GetToneMappingScaleLinear 0x180037bb0 (1 1 1 without HDR)
		constexpr int GetFogModeSlot = 45;
		constexpr int GetFogColorSlot = 50;
		constexpr int GetFogDistancesSlot = 137;
		constexpr int GetToneMappingScaleLinearSlot = 152;
		/// There's no getter for it. The queued FogMaxDensity (0x180031330 in 2026.09.17) keeps it with
		/// movss [rcx + x], xmm1 after the call queue's two loads, and x is read from there. The immediate context forwards
		/// it to the shader API instead, so it's taken as 1 there
		constexpr int FogMaxDensitySlot = 165;
		constexpr std::uint8_t FogMaxDensityStore[] = {0xF3, 0x0F, 0x11, 0x89};
		constexpr std::size_t FogMaxDensityStoreAt = 14;

		/// The context, held for the call
		template <class Fn>
		auto WithContext(Fn fn) -> std::optional<decltype(fn(static_cast<void*>(nullptr)))>
		{
			if (!binary_ || !binary_->materialSystemGlobal)
				return std::nullopt;
			auto* materials = *reinterpret_cast<void**>(binary_->materialSystemGlobal);
			if (!materials)
				return std::nullopt;
			auto* context = Virtual<GetRenderContextFn>(materials, binary_->getRenderContextSlot)(materials);
			if (!context)
				return std::nullopt;
			Virtual<RenderContextFn>(context, RenderContextAddRefSlot)(context);
			auto out = fn(context);
			Virtual<RenderContextFn>(context, RenderContextReleaseSlot)(context);
			return out;
		}

		bool IsIdentity(const Matrix& m)
		{
			for (int i = 0; i < 16; ++i)
			{
				if (m[i] != (i % 5 == 0 ? 1.0f : 0.0f))
					return false;
			}
			return true;
		}
	}

	std::optional<std::array<float, 16>> CurrentViewProjection()
	{
		if (!binary_ || !binary_->materialSystemGlobal)
			return std::nullopt;
		auto* materials = *reinterpret_cast<void**>(binary_->materialSystemGlobal);
		if (!materials)
			return std::nullopt;
		auto* context = Virtual<GetRenderContextFn>(materials, binary_->getRenderContextSlot)(materials);
		if (!context)
			return std::nullopt;
		Virtual<RenderContextFn>(context, RenderContextAddRefSlot)(context);
		Matrix view{};
		Matrix projection{};
		auto getMatrix = Virtual<GetMatrixFn>(context, binary_->getMatrixSlot);
		getMatrix(context, MaterialView, &view);
		getMatrix(context, MaterialProjection, &projection);
		Virtual<RenderContextFn>(context, RenderContextReleaseSlot)(context);
		Matrix out{};
		for (int r = 0; r < 4; ++r)
			for (int c = 0; c < 4; ++c)
				for (int k = 0; k < 4; ++k)
					out[static_cast<std::size_t>(r * 4 + c)] += projection[static_cast<std::size_t>(r * 4 + k)] * view[static_cast<std::size_t>(k * 4 + c)];
		return out;
	}

	std::optional<std::array<float, 16>> CurrentProjection()
	{
		return WithContext([](void* context) {
			Matrix out{};
			Virtual<GetMatrixFn>(context, binary_->getMatrixSlot)(context, MaterialProjection, &out);
			return out;
		});
	}

	std::optional<std::array<float, 3>> CurrentEye()
	{
		auto view = WithContext([](void* context) {
			Matrix out{};
			Virtual<GetMatrixFn>(context, binary_->getMatrixSlot)(context, MaterialView, &out);
			return out;
		});
		if (!view)
			return std::nullopt;
		// the inverse of a rotation then a move: -R^T t
		const auto& m = *view;
		std::array<float, 3> eye{};
		for (int c = 0; c < 3; ++c)
			eye[static_cast<std::size_t>(c)] = -(m[static_cast<std::size_t>(c)] * m[3] + m[static_cast<std::size_t>(4 + c)] * m[7] +
				m[static_cast<std::size_t>(8 + c)] * m[11]);
		return eye;
	}

	std::optional<ViewFog> CurrentFog()
	{
		return WithContext([](void* context) {
			ViewFog fog;
			fog.mode = static_cast<FogMode>(Virtual<int (*)(void*)>(context, GetFogModeSlot)(context));
			Virtual<void (*)(void*, unsigned char*)>(context, GetFogColorSlot)(context, fog.colour.data());
			Virtual<void (*)(void*, float*, float*, float*)>(context, GetFogDistancesSlot)(context, &fog.start, &fog.end, &fog.fogZ);
			const auto* setter = static_cast<const std::uint8_t*>((*reinterpret_cast<void***>(context))[FogMaxDensitySlot]);
			if (std::memcmp(setter + FogMaxDensityStoreAt, FogMaxDensityStore, sizeof(FogMaxDensityStore)) == 0)
			{
				std::int32_t at = 0;
				std::memcpy(&at, setter + FogMaxDensityStoreAt + sizeof(FogMaxDensityStore), sizeof(at));
				std::memcpy(&fog.maxDensity, static_cast<const std::uint8_t*>(context) + at, sizeof(float));
			}
			return fog;
		});
	}

	float ToneMappingScale()
	{
		return WithContext([](void* context) {
			std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
			Virtual<void (*)(void*, std::array<float, 3>*)>(context, GetToneMappingScaleLinearSlot)(context, &scale);
			return scale[0];
		}).value_or(1.0f);
	}

	void SetRenderSpaceBinary(const ClientBinary& binary)
	{
		stored_ = binary;
		binary_ = &stored_;
	}

	RenderSpace CurrentRenderSpace()
	{
		if (!binary_ || !binary_->materialSystemGlobal)
			return {};
		auto* materials = *reinterpret_cast<void**>(binary_->materialSystemGlobal);
		if (!materials)
			return {};
		auto* context = Virtual<GetRenderContextFn>(materials, binary_->getRenderContextSlot)(materials);
		if (!context)
			return {};
		Virtual<RenderContextFn>(context, RenderContextAddRefSlot)(context);
		Matrix view{};
		Matrix model{};
		auto getMatrix = Virtual<GetMatrixFn>(context, binary_->getMatrixSlot);
		getMatrix(context, MaterialView, &view);
		getMatrix(context, MaterialModel, &model);
		Virtual<RenderContextFn>(context, RenderContextReleaseSlot)(context);
		return {.view3D = !IsIdentity(view), .modelIdentity = IsIdentity(model)};
	}
}
