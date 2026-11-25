#include "gmx/platform/background_window.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"

#include <format>
#include <string>
#include <vector>
#include <windows.h>

namespace gmx::platform
{
	namespace
	{
		// off every monitor
		constexpr int OffScreen = -20000;

		using CreateWindowExAFn = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
		using CreateWindowExWFn = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
		using SetWindowPosFn = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
		using MoveWindowFn = BOOL(WINAPI*)(HWND, int, int, int, int, BOOL);
		using ShowWindowFn = BOOL(WINAPI*)(HWND, int);
		using WindowFn = BOOL(WINAPI*)(HWND);
		using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
		using SetCursorPosFn = BOOL(WINAPI*)(int, int);

		struct State
		{
			std::vector<Detour> detours;
			CreateWindowExAFn createA = nullptr;
			CreateWindowExWFn createW = nullptr;
			SetWindowPosFn setWindowPos = nullptr;
			MoveWindowFn moveWindow = nullptr;
			ShowWindowFn showWindow = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		bool TopLevel(DWORD style, HWND parent)
		{
			return !parent && !(style & WS_CHILD);
		}

		bool TopLevel(HWND window)
		{
			return window && !(GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD) && !GetParent(window);
		}

		HWND WINAPI CreateWindowExAHook(DWORD exStyle, LPCSTR className, LPCSTR name, DWORD style, int x, int y, int width,
			int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID param)
		{
			if (TopLevel(style, parent))
			{
				exStyle |= WS_EX_NOACTIVATE;
				x = y = OffScreen;
			}
			return Current().createA(exStyle, className, name, style, x, y, width, height, parent, menu, instance, param);
		}

		HWND WINAPI CreateWindowExWHook(DWORD exStyle, LPCWSTR className, LPCWSTR name, DWORD style, int x, int y, int width,
			int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID param)
		{
			if (TopLevel(style, parent))
			{
				exStyle |= WS_EX_NOACTIVATE;
				x = y = OffScreen;
			}
			return Current().createW(exStyle, className, name, style, x, y, width, height, parent, menu, instance, param);
		}

		BOOL WINAPI SetWindowPosHook(HWND window, HWND after, int x, int y, int width, int height, UINT flags)
		{
			if (TopLevel(window))
			{
				x = y = OffScreen;
				flags |= SWP_NOACTIVATE | SWP_NOZORDER;
			}
			return Current().setWindowPos(window, after, x, y, width, height, flags);
		}

		BOOL WINAPI MoveWindowHook(HWND window, int x, int y, int width, int height, BOOL repaint)
		{
			if (TopLevel(window))
				x = y = OffScreen;
			return Current().moveWindow(window, x, y, width, height, repaint);
		}

		BOOL WINAPI ShowWindowHook(HWND window, int command)
		{
			if (TopLevel(window) && command != SW_HIDE && command != SW_MINIMIZE)
				command = SW_SHOWNOACTIVATE;
			return Current().showWindow(window, command);
		}

		std::string Narrow(LPCWSTR text)
		{
			std::string narrow;
			for (auto* c = text; c && *c; ++c)
				narrow.push_back(*c < 128 ? static_cast<char>(*c) : '?');
			return narrow;
		}

		// what would have popped up goes to the log, answered OK
		int WINAPI MessageBoxAHook(HWND, LPCSTR text, LPCSTR caption, UINT)
		{
			Log::Warning("message box kept in the background: {}: {}", caption ? caption : "", text ? text : "");
			return IDOK;
		}

		int WINAPI MessageBoxWHook(HWND, LPCWSTR text, LPCWSTR caption, UINT)
		{
			Log::Warning("message box kept in the background: {}: {}", Narrow(caption), Narrow(text));
			return IDOK;
		}

		int WINAPI MessageBoxExAHook(HWND window, LPCSTR text, LPCSTR caption, UINT type, WORD)
		{
			return MessageBoxAHook(window, text, caption, type);
		}

		int WINAPI MessageBoxExWHook(HWND window, LPCWSTR text, LPCWSTR caption, UINT type, WORD)
		{
			return MessageBoxWHook(window, text, caption, type);
		}

		BOOL WINAPI RefuseWindow(HWND)
		{
			return TRUE;
		}

		BOOL WINAPI RefuseClip(const RECT*)
		{
			return TRUE;
		}

		BOOL WINAPI RefuseCursor(int, int)
		{
			return TRUE;
		}
	}

	std::expected<void, std::string> KeepWindowsInBackground()
	{
		auto user32 = LoadLibraryW(L"user32.dll");
		if (!user32)
			return std::unexpected("user32.dll isn't there");
		auto& state = Current();
		auto hook = [&](const char* name, void* replacement, void** original) -> std::expected<void, std::string> {
			auto* target = reinterpret_cast<void*>(GetProcAddress(user32, name));
			if (!target)
				return std::unexpected(std::format("user32.dll has no {}", name));
			auto detour = Detour::Create(target, replacement);
			if (!detour)
				return std::unexpected(detour.error());
			if (original)
				*original = detour->Original<void*>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detours.push_back(std::move(*detour));
			return {};
		};
		for (auto hooked : {
				 hook("CreateWindowExA", reinterpret_cast<void*>(&CreateWindowExAHook), reinterpret_cast<void**>(&state.createA)),
				 hook("CreateWindowExW", reinterpret_cast<void*>(&CreateWindowExWHook), reinterpret_cast<void**>(&state.createW)),
				 hook("SetWindowPos", reinterpret_cast<void*>(&SetWindowPosHook), reinterpret_cast<void**>(&state.setWindowPos)),
				 hook("MoveWindow", reinterpret_cast<void*>(&MoveWindowHook), reinterpret_cast<void**>(&state.moveWindow)),
				 hook("ShowWindow", reinterpret_cast<void*>(&ShowWindowHook), reinterpret_cast<void**>(&state.showWindow)),
				 hook("SetForegroundWindow", reinterpret_cast<void*>(&RefuseWindow), nullptr),
				 hook("BringWindowToTop", reinterpret_cast<void*>(&RefuseWindow), nullptr),
				 hook("ClipCursor", reinterpret_cast<void*>(&RefuseClip), nullptr),
				 hook("SetCursorPos", reinterpret_cast<void*>(&RefuseCursor), nullptr),
				 hook("MessageBoxA", reinterpret_cast<void*>(&MessageBoxAHook), nullptr),
				 hook("MessageBoxW", reinterpret_cast<void*>(&MessageBoxWHook), nullptr),
				 hook("MessageBoxExA", reinterpret_cast<void*>(&MessageBoxExAHook), nullptr),
				 hook("MessageBoxExW", reinterpret_cast<void*>(&MessageBoxExWHook), nullptr),
			 })
		{
			if (!hooked)
				return hooked;
		}
		return {};
	}
}
