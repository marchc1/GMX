#include "gmx/platform/module_watcher.h"

#include "gmx/platform/windows/pe_image.h"

#include <stdexcept>
#include <windows.h>
#include <winternl.h>

namespace gmx::platform
{
	namespace
	{
		// ntdll doesn't ship a header for these
		constexpr ULONG DllLoadedReason = 1;

		struct DllNotificationData
		{
			ULONG flags;
			const UNICODE_STRING* fullDllName;
			const UNICODE_STRING* baseDllName;
			PVOID dllBase;
			ULONG sizeOfImage;
		};

		using DllNotificationFunction = VOID(CALLBACK*)(ULONG reason, const DllNotificationData* data, PVOID context);
		using RegisterFunction = NTSTATUS(NTAPI*)(ULONG flags, DllNotificationFunction callback, PVOID context, PVOID* cookie);
		using UnregisterFunction = NTSTATUS(NTAPI*)(PVOID cookie);

		template <class Function>
		Function NtdllExport(const char* name)
		{
			auto address = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), name);
			if (!address)
				throw std::runtime_error(std::string("ntdll is missing ") + name);
			return reinterpret_cast<Function>(address);
		}
	}

	struct ModuleWatcher::Impl
	{
		Callback callback;
		PVOID cookie = nullptr;

		static VOID CALLBACK OnNotification(ULONG reason, const DllNotificationData* data, PVOID context)
		{
			if (reason != DllLoadedReason)
				return;

			auto self = static_cast<Impl*>(context);
			auto name = windows::LowercaseName({data->baseDllName->Buffer, data->baseDllName->Length / sizeof(wchar_t)});
			self->callback(windows::ImageFromBase(static_cast<HMODULE>(data->dllBase), std::move(name)));
		}
	};

	ModuleWatcher::ModuleWatcher(Callback callback)
		: impl_(std::make_unique<Impl>())
	{
		impl_->callback = std::move(callback);

		static auto registerNotification = NtdllExport<RegisterFunction>("LdrRegisterDllNotification");
		if (registerNotification(0, &Impl::OnNotification, impl_.get(), &impl_->cookie) < 0)
			throw std::runtime_error("LdrRegisterDllNotification failed");
	}

	ModuleWatcher::~ModuleWatcher()
	{
		static auto unregisterNotification = NtdllExport<UnregisterFunction>("LdrUnregisterDllNotification");
		unregisterNotification(impl_->cookie);
	}
}
