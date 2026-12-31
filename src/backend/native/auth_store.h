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
enum class AuthSessionState
{
    Unknown = 0,
    Valid = 1,
    SignedOut = 2
};

struct AuthRefreshResult
{
    bool ok = false;
    bool rotated = false;
    bool rejected = false;
    int status = 0;
    int next_interval_sec = 600;
    std::string error;
};

std::string auth_file_path();

// Current Cookie header: the runtime jar if it belongs to the current
// browser.json snapshot, otherwise browser.json's cookie.
std::string auth_cookie_header();

// True when the current auth file carries a non-empty cookie.
bool auth_cookie_available();

// Session state confirmed against YouTube (not merely "a cookie exists").
void auth_set_session_state(AuthSessionState state);
AuthSessionState auth_session_state();
bool auth_session_signed_out();
void auth_reset_session_state();
void auth_note_server_logged_in(bool logged_in);

// Merge one "Set-Cookie: name=value; Path=..." value into a Cookie header.
// Expired/cleared cookies are removed. Returns true when the header changed.
// This is for transient request jars; persistent updates go through
// auth_remember_set_cookies so a logout page cannot erase the stored session.
bool cookie_merge_set_cookie(std::string &jar, const std::string &set_cookie);

// Persist rotated cookies returned by YouTube/Google for the current snapshot.
// Only non-empty __Secure-*PSIDTS updates are stored; other cookies and
// deletion directives are ignored. When sent_cookie is given, a Set-Cookie is
// ignored if another request (or a new sign-in) already changed that cookie
// since the request was sent.
void auth_remember_set_cookies(const std::vector<std::string> &set_cookies,
                               const std::string &sent_cookie = std::string());

// One browser-style rotation request. Only *PSIDTS values may change; the
// server's next cadence (identity.hfcr) is returned in next_interval_sec.
// Safe to call from a background worker.
AuthRefreshResult auth_refresh_session();

// Parse the rotation interval from a RotateCookies response body (exposed for
// tests). Returns the default when the field is absent or out of range.
int auth_parse_rotation_interval(const std::string &body);
} // namespace native
