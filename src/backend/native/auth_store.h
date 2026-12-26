#pragma once

#include <string>
#include <vector>

// Shared cookie store for the native and Python backends.
//
// browser.json (written by the sign-in helper) is a frozen snapshot. Google
// rotates PSIDTS/SIDCC/RTS cookies during normal use; a snapshot that never
// learns the new values eventually gets treated as signed out. The runtime
// file next to browser.json keeps those rotations without touching
// browser.json itself (the app watches its mtime for real sign-ins).
namespace native
{
std::string auth_file_path();

// Current Cookie header: the runtime jar if it belongs to the current
// browser.json snapshot, otherwise browser.json's cookie.
std::string auth_cookie_header();

// True when the current auth file carries a non-empty cookie.
bool auth_cookie_available();

// Merge one "Set-Cookie: name=value; Path=..." value into a Cookie header.
// Expired/cleared cookies are removed. Returns true when the header changed.
bool cookie_merge_set_cookie(std::string &jar, const std::string &set_cookie);

// Persist rotated cookies returned by YouTube/Google for the current snapshot.
// When sent_cookie is given, a Set-Cookie is ignored if another request (or a
// new sign-in) already changed that cookie since this request was sent.
void auth_remember_set_cookies(const std::vector<std::string> &set_cookies,
                              const std::string &sent_cookie = std::string());

// Best-effort keep-alive: ask Google to rotate cookies and load youtube.com
// with the current jar. Safe to call from a background worker.
bool auth_refresh_session(std::string *error = nullptr);
} // namespace native
