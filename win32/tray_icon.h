#pragma once

// Windows notification-area (system tray) icon.
//
// crossfade keeps a warm background instance alive when the window is closed,
// so the tray icon is the visible handle for that instance: click it to
// restore the window, or right-click for playback and quit actions. The icon
// lives on its own message thread so the SDL/ImGui loop never has to pump
// tray messages or subclass the SDL window procedure.

#include <functional>
#include <string>

namespace tray_icon
{
struct Callbacks
{
    std::function<void()> show;
    std::function<void()> toggle_play;
    std::function<void()> next;
    std::function<void()> previous;
    std::function<void()> quit;
};

// Create the tray icon and start its message thread. Returns false (and fills
// `error` when supplied) if the message window or initial icon registration
// failed; the caller should keep running without a tray icon in that case.
bool install(const Callbacks &callbacks, std::string *error = nullptr);

// Update the tooltip and the Play/Pause menu label. Safe to call from any
// thread; repeated calls with unchanged state are cheap no-ops.
void update(bool playing, const std::string &title, const std::string &artist);

// Remove the icon and stop the message thread. Idempotent.
void uninstall();

// True while the icon is currently registered with the shell.
bool active();

// Last Win32 error reported by the tray layer ("" when healthy).
std::string last_error();
} // namespace tray_icon
