#include "tray_icon.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#ifndef NIF_SHOWTIP
#define NIF_SHOWTIP 0x00000080
#endif
#ifndef NOTIFYICON_VERSION_4
#define NOTIFYICON_VERSION_4 4
#endif
#ifndef NIN_SELECT
#define NIN_SELECT (WM_USER + 0)
#endif
#ifndef NIN_KEYSELECT
#define NIN_KEYSELECT (WM_USER + 1)
#endif
#ifndef NIN_BALLOONUSERCLICK
#define NIN_BALLOONUSERCLICK (WM_USER + 5)
#endif

namespace tray_icon
{
namespace
{
// Resource ids from win32/crossfade.rc (same variants the window chrome uses).
constexpr int kAppIcon = 101;
constexpr int kAppIconLight = 102;

constexpr UINT kMsgTray = WM_APP + 100;
constexpr UINT kMsgUpdate = WM_APP + 101;
constexpr UINT kMsgQuit = WM_APP + 102;
constexpr UINT_PTR kRetryTimer = 1;
constexpr UINT kTrayIconId = 1;
constexpr UINT kMenuShow = 1001;
constexpr UINT kMenuPlayPause = 1002;
constexpr UINT kMenuNext = 1003;
constexpr UINT kMenuPrevious = 1004;
constexpr UINT kMenuQuit = 1005;
constexpr wchar_t kWindowClass[] = L"crossfade-tray-window";

std::wstring widen(const std::string &s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

std::string describe_error(DWORD code)
{
    if (code == 0)
        return {};
    wchar_t *buffer = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&buffer, 0, nullptr);
    std::string message;
    if (len && buffer)
    {
        const int n = WideCharToMultiByte(CP_UTF8, 0, buffer, (int)len, nullptr, 0, nullptr,
                                          nullptr);
        if (n > 0)
        {
            message.resize((size_t)n);
            WideCharToMultiByte(CP_UTF8, 0, buffer, (int)len, message.data(), n, nullptr,
                                nullptr);
        }
        while (!message.empty() &&
               (message.back() == '\r' || message.back() == '\n' || message.back() == ' '))
            message.pop_back();
    }
    if (buffer)
        LocalFree(buffer);
    if (message.empty())
        message = "Win32 error " + std::to_string((unsigned long)code);
    return message;
}

bool system_uses_light_theme()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    const bool ok = RegQueryValueExW(key, L"SystemUsesLightTheme", nullptr, &type,
                                     (BYTE *)&value, &size) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok && value != 0;
}

HICON load_icon(HINSTANCE instance)
{
    const int res_id = system_uses_light_theme() ? kAppIconLight : kAppIcon;
    const int cx = GetSystemMetrics(SM_CXSMICON);
    const int cy = GetSystemMetrics(SM_CYSMICON);
    HICON icon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(res_id), IMAGE_ICON, cx, cy,
                                   LR_SHARED);
    if (!icon)
        icon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(res_id), IMAGE_ICON, 0, 0,
                                 LR_DEFAULTSIZE | LR_SHARED);
    return icon;
}

std::wstring make_tooltip(bool playing, const std::wstring &title,
                          const std::wstring &artist)
{
    std::wstring tip = playing ? L"crossfade" : L"crossfade (paused)";
    if (!title.empty())
    {
        tip += L" - ";
        tip += title;
        if (!artist.empty())
        {
            tip += L" - ";
            tip += artist;
        }
    }
    // NOTIFYICONDATA.szTip is 128 wide chars including the terminator.
    if (tip.size() > 127)
        tip.resize(127);
    return tip;
}

struct ThreadState
{
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    HICON icon = nullptr;
    bool icon_added = false;
    bool playing = false;
    std::wstring title;
    std::wstring artist;
    UINT taskbar_created_message = 0;
    DWORD last_error = 0;
    Callbacks callbacks;
};

// State shared between the UI thread (update) and the tray thread (WndProc).
std::mutex g_state_mutex;
bool g_state_playing = false;
std::wstring g_state_title;
std::wstring g_state_artist;
bool g_state_initialized = false;

std::atomic<HWND> g_hwnd{nullptr};
std::atomic<bool> g_active{false};
std::mutex g_error_mutex;
std::string g_last_error;

std::mutex g_lifecycle_mutex;
std::thread g_thread;

void set_error(const std::string &message)
{
    std::lock_guard<std::mutex> lock(g_error_mutex);
    g_last_error = message;
}

bool add_icon(ThreadState *state)
{
    if (!state || !state->hwnd || state->icon_added)
        return state && state->icon_added;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = state->hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = kMsgTray;
    nid.hIcon = state->icon;
    const std::wstring tip = make_tooltip(state->playing, state->title, state->artist);
    wcsncpy(nid.szTip, tip.c_str(), sizeof(nid.szTip) / sizeof(nid.szTip[0]) - 1);
    if (!Shell_NotifyIconW(NIM_ADD, &nid))
    {
        const DWORD err = GetLastError();
        state->last_error = err;
        set_error("could not add the tray icon: " + describe_error(err));
        // Explorer may still be starting (e.g. a hidden login launch); retry.
        SetTimer(state->hwnd, kRetryTimer, 2000, nullptr);
        return false;
    }

    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    state->icon_added = true;
    state->last_error = 0;
    KillTimer(state->hwnd, kRetryTimer);
    set_error({});
    g_active.store(true, std::memory_order_release);
    return true;
}

void remove_icon(ThreadState *state)
{
    if (!state || !state->icon_added)
        return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = state->hwnd;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    state->icon_added = false;
    g_active.store(false, std::memory_order_release);
}

void update_icon(ThreadState *state)
{
    if (!state || !state->icon_added)
        return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = state->hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_TIP | NIF_SHOWTIP;
    const std::wstring tip = make_tooltip(state->playing, state->title, state->artist);
    wcsncpy(nid.szTip, tip.c_str(), sizeof(nid.szTip) / sizeof(nid.szTip[0]) - 1);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void refresh_state_from_shared(ThreadState *state)
{
    std::lock_guard<std::mutex> lock(g_state_mutex);
    state->playing = g_state_playing;
    state->title = g_state_title;
    state->artist = g_state_artist;
    g_state_initialized = true;
    update_icon(state);
}

void show_context_menu(ThreadState *state)
{
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    AppendMenuW(menu, MF_STRING, kMenuShow, L"Show crossfade");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuPlayPause,
                state->playing ? L"Pause" : L"Play");
    AppendMenuW(menu, MF_STRING, kMenuNext, L"Next track");
    AppendMenuW(menu, MF_STRING, kMenuPrevious, L"Previous track");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit crossfade");
    SetMenuDefaultItem(menu, kMenuShow, FALSE);

    POINT pt{};
    GetCursorPos(&pt);
    // Required so the menu closes properly when the user clicks elsewhere.
    SetForegroundWindow(state->hwnd);
    const UINT command =
        TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y,
                         state->hwnd, nullptr);
    PostMessageW(state->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    std::function<void()> action;
    switch (command)
    {
    case kMenuShow: action = state->callbacks.show; break;
    case kMenuPlayPause: action = state->callbacks.toggle_play; break;
    case kMenuNext: action = state->callbacks.next; break;
    case kMenuPrevious: action = state->callbacks.previous; break;
    case kMenuQuit: action = state->callbacks.quit; break;
    default: break;
    }
    if (action)
        action();
}

LRESULT CALLBACK tray_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    ThreadState *state =
        (ThreadState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_NCCREATE)
    {
        const CREATESTRUCTW *create = (const CREATESTRUCTW *)lparam;
        state = (ThreadState *)create->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);
        if (state)
            state->hwnd = hwnd;
        return TRUE;
    }
    if (!state)
        return DefWindowProcW(hwnd, message, wparam, lparam);

    if (message == kMsgTray)
    {
        const UINT event = LOWORD(lparam);
        switch (event)
        {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case NIN_BALLOONUSERCLICK:
        case WM_LBUTTONUP:
            if (state->callbacks.show)
                state->callbacks.show();
            return 0;
        case WM_CONTEXTMENU:
        case WM_RBUTTONUP:
            show_context_menu(state);
            return 0;
        default:
            return 0;
        }
    }
    if (message == kMsgUpdate)
    {
        refresh_state_from_shared(state);
        return 0;
    }
    if (message == kMsgQuit)
    {
        DestroyWindow(hwnd);
        return 0;
    }
    if (message == WM_CLOSE)
    {
        DestroyWindow(hwnd);
        return 0;
    }
    if (message == WM_TIMER && wparam == kRetryTimer)
    {
        if (add_icon(state))
            KillTimer(hwnd, kRetryTimer);
        return 0;
    }
    if (message == WM_SETTINGCHANGE)
    {
        // The taskbar switched light/dark: pick the read-on-taskbar mark.
        state->icon = load_icon(state->instance);
        if (state->icon_added)
        {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd;
            nid.uID = kTrayIconId;
            nid.uFlags = NIF_ICON;
            nid.hIcon = state->icon;
            Shell_NotifyIconW(NIM_MODIFY, &nid);
        }
        return 0;
    }
    if (state->taskbar_created_message && message == state->taskbar_created_message)
    {
        // Explorer restarted: re-register the icon with the new tray.
        state->icon_added = false;
        state->icon = load_icon(state->instance);
        g_active.store(false, std::memory_order_release);
        add_icon(state);
        return 0;
    }
    if (message == WM_DESTROY)
    {
        KillTimer(hwnd, kRetryTimer);
        remove_icon(state);
        state->hwnd = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

struct StartupResult
{
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
    std::string error;
};

void tray_thread(Callbacks callbacks, std::shared_ptr<StartupResult> startup)
{
    ThreadState state;
    state.callbacks = std::move(callbacks);
    state.instance = GetModuleHandleW(nullptr);
    state.taskbar_created_message = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = tray_window_proc;
    wc.hInstance = state.instance;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        const DWORD err = GetLastError();
        {
            std::lock_guard<std::mutex> lock(startup->mutex);
            startup->done = true;
            startup->ok = false;
            startup->error = "could not register the tray window class: " + describe_error(err);
        }
        startup->cv.notify_one();
        return;
    }

    HWND hwnd = CreateWindowExW(0, kWindowClass, L"crossfade tray", WS_OVERLAPPED, 0, 0, 0,
                                0, nullptr, nullptr, state.instance, &state);
    if (!hwnd)
    {
        const DWORD err = GetLastError();
        {
            std::lock_guard<std::mutex> lock(startup->mutex);
            startup->done = true;
            startup->ok = false;
            startup->error = "could not create the tray window: " + describe_error(err);
        }
        startup->cv.notify_one();
        return;
    }
    state.hwnd = hwnd;
    g_hwnd.store(hwnd, std::memory_order_release);

    state.icon = load_icon(state.instance);
    refresh_state_from_shared(&state);
    add_icon(&state);

    {
        std::lock_guard<std::mutex> lock(startup->mutex);
        startup->done = true;
        startup->ok = true;
    }
    startup->cv.notify_one();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    remove_icon(&state);
    g_hwnd.store(nullptr, std::memory_order_release);
    g_active.store(false, std::memory_order_release);
}
} // namespace

bool install(const Callbacks &callbacks, std::string *error)
{
    std::lock_guard<std::mutex> lifecycle(g_lifecycle_mutex);
    if (g_thread.joinable())
        return active();

    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_state_playing = false;
        g_state_title.clear();
        g_state_artist.clear();
        g_state_initialized = false;
    }
    g_hwnd.store(nullptr, std::memory_order_release);

    auto startup = std::make_shared<StartupResult>();
    g_thread = std::thread(tray_thread, callbacks, startup);

    std::unique_lock<std::mutex> lock(startup->mutex);
    startup->cv.wait(lock, [&]() { return startup->done; });
    const bool ok = startup->ok;
    const std::string startup_error = startup->error;
    lock.unlock();

    if (!ok)
    {
        if (g_thread.joinable())
            g_thread.join();
        set_error(startup_error);
        if (error)
            *error = startup_error;
        return false;
    }
    // A failed initial NIM_ADD is not fatal: the thread retries when Explorer
    // is ready and the caller keeps running.
    if (error)
        *error = last_error();
    return true;
}

void update(bool playing, const std::string &title, const std::string &artist)
{
    const std::wstring wide_title = widen(title);
    const std::wstring wide_artist = widen(artist);
    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        if (g_state_initialized && g_state_playing == playing &&
            g_state_title == wide_title && g_state_artist == wide_artist)
            return;
        g_state_playing = playing;
        g_state_title = wide_title;
        g_state_artist = wide_artist;
    }
    if (HWND hwnd = g_hwnd.load(std::memory_order_acquire))
        PostMessageW(hwnd, kMsgUpdate, 0, 0);
}

void uninstall()
{
    std::lock_guard<std::mutex> lifecycle(g_lifecycle_mutex);
    if (!g_thread.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_state_initialized = false;
    }
    if (HWND hwnd = g_hwnd.load(std::memory_order_acquire))
        PostMessageW(hwnd, kMsgQuit, 0, 0);
    g_thread.join();
    g_hwnd.store(nullptr, std::memory_order_release);
    g_active.store(false, std::memory_order_release);
}

bool active()
{
    return g_active.load(std::memory_order_acquire);
}

std::string last_error()
{
    std::lock_guard<std::mutex> lock(g_error_mutex);
    return g_last_error;
}
} // namespace tray_icon
