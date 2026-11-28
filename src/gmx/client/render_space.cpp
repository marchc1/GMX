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
