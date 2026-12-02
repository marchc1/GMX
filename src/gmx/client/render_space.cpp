#include "gmx/client/render_space.h"

#include <array>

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
