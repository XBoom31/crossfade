#include "auth_store.h"

#include "atomic_file.h"
#include "http.h"
#include "json_value.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace native
{
namespace
{
using CookiePair = std::pair<std::string, std::string>;
using CookiePairs = std::vector<CookiePair>;

std::mutex g_auth_mutex;
std::mutex g_refresh_mutex;
std::atomic<int> g_session_state{static_cast<int>(AuthSessionState::Unknown)};

// Same ordered subset the browser's RotateCookies request uses. Sending
// visitor or unrelated cookies makes accounts.youtube.com reject the call.
const char *const kRotationCookieNames[] = {
    "SID", "HSID", "SSID", "APISID", "SAPISID", "LSID", "OSID",
    "__Secure-1PSID", "__Secure-3PSID",
    "__Secure-1PAPISID", "__Secure-3PAPISID",
    "__Secure-1PSIDTS", "__Secure-3PSIDTS",
    "SIDCC", "__Secure-1PSIDCC", "__Secure-3PSIDCC",
};

std::string env_value(const char *name)
{
    const char *value = std::getenv(name);
    return value && *value ? std::string(value) : std::string();
}

std::string config_dir()
{
    if (const std::string env = env_value("P100_CONFIG_DIR"); !env.empty())
        return env;
#ifdef P100_WINDOWS
    if (const std::string appdata = env_value("APPDATA"); !appdata.empty())
        return (std::filesystem::path(appdata) / "crossfade").string();
    if (const std::string home = env_value("USERPROFILE"); !home.empty())
        return (std::filesystem::path(home) / ".config" / "crossfade").string();
#else
    if (const std::string xdg = env_value("XDG_CONFIG_HOME"); !xdg.empty())
        return (std::filesystem::path(xdg) / "crossfade").string();
    if (const std::string home = env_value("HOME"); !home.empty())
        return (std::filesystem::path(home) / ".config" / "crossfade").string();
#endif
    return ".";
}

std::string runtime_path_for(const std::string &auth_path)
{
    std::filesystem::path path(auth_path);
    std::filesystem::path dir = path.parent_path();
    if (dir.empty())
        dir = ".";
    return (dir / ".runtime-cookies.json").string();
}

std::string rotation_state_path_for(const std::string &auth_path)
{
    std::filesystem::path path(auth_path);
    std::filesystem::path dir = path.parent_path();
    if (dir.empty())
        dir = ".";
    return (dir / ".runtime-rotation.json").string();
}

bool read_file(const std::string &path, std::string &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.good())
        return false;
    out.assign(std::istreambuf_iterator<char>(in),
               std::istreambuf_iterator<char>());
    return true;
}

std::string trim_ws(const std::string &s)
{
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' ||
                     s[b - 1] == '\r' || s[b - 1] == '\n'))
        --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string clean_cookie_header(std::string s)
{
    s.erase(std::remove_if(s.begin(), s.end(),
                           [](char c) { return c == '\r' || c == '\n'; }),
            s.end());
    return s;
}

bool parse_browser_auth(const std::string &text, std::string &cookie,
                        std::string &user_agent)
{
    jsonv::Value root;
    std::string error;
    if (!jsonv::Value::parse(text, root, error) || !root.is_object())
        return false;
    cookie = clean_cookie_header(root.str("cookie"));
    user_agent = root.str("user-agent");
    return !cookie.empty();
}

std::string fnv1a_64(const std::string &text)
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text)
    {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    char out[17];
    std::snprintf(out, sizeof(out), "%016llx",
                  static_cast<unsigned long long>(hash));
    return std::string(out);
}

void upsert_pair(CookiePairs &pairs, const std::string &name,
                 const std::string &value)
{
    for (CookiePair &p : pairs)
    {
        if (p.first == name)
        {
            p.second = value;
            return;
        }
    }
    pairs.emplace_back(name, value);
}

bool remove_pair(CookiePairs &pairs, const std::string &name)
{
    const auto it = std::find_if(pairs.begin(), pairs.end(),
                                 [&](const CookiePair &p) {
                                     return p.first == name;
                                 });
    if (it == pairs.end())
        return false;
    pairs.erase(it);
    return true;
}

CookiePairs parse_cookie_header(const std::string &header)
{
    CookiePairs pairs;
    std::size_t pos = 0;
    while (pos <= header.size())
    {
        const std::size_t end = header.find(';', pos);
        std::string part = trim_ws(header.substr(
            pos, end == std::string::npos ? std::string::npos : end - pos));
        const std::size_t eq = part.find('=');
        if (eq != std::string::npos && eq > 0)
        {
            std::string name = trim_ws(part.substr(0, eq));
            std::string value = trim_ws(part.substr(eq + 1));
            if (!name.empty())
                upsert_pair(pairs, name, value);
        }
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    return pairs;
}

std::string serialize_cookie_header(const CookiePairs &pairs)
{
    std::string out;
    for (const CookiePair &p : pairs)
    {
        if (p.first.empty())
            continue;
        if (!out.empty())
            out += "; ";
        out += p.first;
        out += '=';
        out += p.second;
    }
    return out;
}

bool find_pair(const CookiePairs &pairs, const std::string &name,
               std::string &value)
{
    for (const CookiePair &p : pairs)
    {
        if (p.first == name)
        {
            value = p.second;
            return true;
        }
    }
    return false;
}

std::string pair_value(const CookiePairs &pairs, const std::string &name)
{
    std::string value;
    find_pair(pairs, name, value);
    return value;
}

struct SetCookieParts
{
    std::string name;
    std::string value;
    std::string attrs;
    bool valid = false;
};

SetCookieParts parse_set_cookie(const std::string &set_cookie)
{
    SetCookieParts out;
    const std::size_t semi = set_cookie.find(';');
    const std::string pair =
        set_cookie.substr(0, semi == std::string::npos ? std::string::npos : semi);
    const std::size_t eq = pair.find('=');
    if (eq == std::string::npos || eq == 0)
        return out;
    out.name = trim_ws(pair.substr(0, eq));
    out.value = trim_ws(pair.substr(eq + 1));
    out.attrs = semi == std::string::npos ? std::string() : set_cookie.substr(semi + 1);
    out.valid = !out.name.empty();
    return out;
}

bool set_cookie_deletes(const SetCookieParts &parts)
{
    if (parts.value.empty())
        return true;
    const std::string lowered = lower(parts.attrs);
    const std::size_t max_age = lowered.find("max-age=");
    if (max_age != std::string::npos)
    {
        const char *begin = lowered.c_str() + max_age + 8;
        char *end = nullptr;
        const long seconds = std::strtol(begin, &end, 10);
        if (end != begin && seconds <= 0)
            return true;
    }
    if (lowered.find("01 jan 1970") != std::string::npos ||
        lowered.find("01-jan-1970") != std::string::npos)
        return true;
    return false;
}

// Transient request jars follow deletion directives normally.
bool apply_set_cookie(CookiePairs &pairs, const std::string &set_cookie)
{
    const SetCookieParts parts = parse_set_cookie(set_cookie);
    if (!parts.valid)
        return false;
    if (set_cookie_deletes(parts))
        return remove_pair(pairs, parts.name);
    for (CookiePair &p : pairs)
    {
        if (p.first == parts.name)
        {
            if (p.second == parts.value)
                return false;
            p.second = parts.value;
            return true;
        }
    }
    pairs.emplace_back(parts.name, parts.value);
    return true;
}

// Persistent runtime jar: only non-empty auth-cookie updates are accepted.
// YouTube answers a rejected session with Set-Cookie deletion headers; those
// used to wipe every auth cookie from the runtime jar. Session validity is
// recorded separately and a new sign-in replaces the whole snapshot.
bool apply_persistent_set_cookie(CookiePairs &pairs, const std::string &set_cookie)
{
    const SetCookieParts parts = parse_set_cookie(set_cookie);
    // Only the two rotating session tokens are ever persisted; ordinary
    // responses (and logout payloads) must not overwrite the long-lived jar.
    const bool rotating = parts.name == "__Secure-1PSIDTS" ||
                          parts.name == "__Secure-3PSIDTS";
    if (!parts.valid || set_cookie_deletes(parts) || !rotating)
        return false;
    std::string fresh = parts.value;
    if (fresh.size() >= 2 && fresh.front() == '"' && fresh.back() == '"')
        fresh = fresh.substr(1, fresh.size() - 2);
    if (fresh.empty())
        return false;
    for (CookiePair &p : pairs)
    {
        if (p.first == parts.name)
        {
            if (p.second == fresh)
                return false;
            p.second = fresh;
            return true;
        }
    }
    pairs.emplace_back(parts.name, fresh);
    return true;
}

bool read_runtime_cookie(const std::string &path, const std::string &signature,
                         std::string &cookie)
{
    std::string text;
    if (!read_file(path, text))
        return false;
    jsonv::Value root;
    std::string error;
    if (!jsonv::Value::parse(text, root, error) || !root.is_object())
        return false;
    if (root.str("base") != signature)
        return false;
    std::string stored = clean_cookie_header(root.str("cookie"));
    if (stored.empty())
        return false;
    cookie = std::move(stored);
    return true;
}

std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            }
            else
            {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

bool write_runtime_cookie(const std::string &path, const std::string &signature,
                          const std::string &cookie)
{
    const std::filesystem::path fs_path(path);
    const std::filesystem::path dir = fs_path.parent_path();
    if (!dir.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
    }
    const std::string payload =
        "{\n  \"v\": 1,\n  \"base\": \"" + json_escape(signature) +
        "\",\n  \"cookie\": \"" + json_escape(cookie) + "\"\n}\n";
    return atomic_file::replace_private_text(path, payload);
}

struct RotationState
{
    std::string base;
    long long last_attempt = 0;
    int interval_sec = 600;
    int rejections = 0;
};

RotationState load_rotation_state(const std::string &path,
                                  const std::string &signature)
{
    RotationState state;
    std::string text;
    if (!read_file(path, text))
        return state;
    jsonv::Value root;
    std::string error;
    if (!jsonv::Value::parse(text, root, error) || !root.is_object())
        return state;
    if (root.str("base") != signature)
        return state;
    state.base = signature;
    state.last_attempt = (long long)root.num("last_attempt", 0);
    state.interval_sec =
        std::max(60, std::min(7200, (int)root.num("interval_sec", 600)));
    state.rejections =
        std::max(0, std::min(12, (int)root.num("rejections", 0)));
    return state;
}

void save_rotation_state(const std::string &path, const RotationState &state)
{
    const std::string payload =
        "{\n  \"v\": 1,\n  \"base\": \"" + json_escape(state.base) +
        "\",\n  \"last_attempt\": " + std::to_string(state.last_attempt) +
        ",\n  \"interval_sec\": " + std::to_string(state.interval_sec) +
        ",\n  \"rejections\": " + std::to_string(state.rejections) + "\n}\n";
    const std::filesystem::path fs_path(path);
    const std::filesystem::path dir = fs_path.parent_path();
    if (!dir.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
    }
    atomic_file::replace_private_text(path, payload);
}

int rotation_wait_seconds(const RotationState &state)
{
    long long wait = std::max(60, std::min(state.interval_sec, 3600));
    const int extra = std::max(0, state.rejections - 1);
    for (int i = 0; i < extra && i < 6; ++i)
        wait *= 2;
    return (int)std::min<long long>(wait, 6LL * 60 * 60);
}

bool load_state_locked(const std::string &path, std::string &text,
                       std::string &base_cookie, std::string &user_agent,
                       std::string &signature)
{
    if (!read_file(path, text))
        return false;
    if (!parse_browser_auth(text, base_cookie, user_agent))
        return false;
    signature = fnv1a_64(text);
    return true;
}

CookiePairs current_pairs_locked(const std::string &auth_path,
                                 const std::string &signature,
                                 const std::string &base_cookie)
{
    CookiePairs pairs = parse_cookie_header(base_cookie);
    std::string runtime;
    if (read_runtime_cookie(runtime_path_for(auth_path), signature, runtime))
    {
        // Runtime updates override the snapshot, but legacy jars stripped by
        // the old logout-page bug may be missing long-lived cookies. Merge any
        // missing base auth cookies back so rotation can still use them.
        for (const CookiePair &p : parse_cookie_header(runtime))
            upsert_pair(pairs, p.first, p.second);
    }
    return pairs;
}

std::string rotation_cookie_header(const CookiePairs &pairs)
{
    std::string out;
    for (const char *name : kRotationCookieNames)
    {
        const std::string value = pair_value(pairs, name);
        if (value.empty())
            continue;
        if (!out.empty())
            out += "; ";
        out += name;
        out += '=';
        out += value;
    }
    return out;
}

bool has_rotation_prerequisites(const CookiePairs &pairs)
{
    const bool primary = !pair_value(pairs, "__Secure-1PSID").empty() ||
                         !pair_value(pairs, "__Secure-3PSID").empty();
    const bool binding = !pair_value(pairs, "SAPISID").empty() ||
                         !pair_value(pairs, "APISID").empty();
    return primary && binding;
}

std::string persistent_psidts_signature(const CookiePairs &pairs)
{
    return pair_value(pairs, "__Secure-1PSIDTS") + "\n" +
           pair_value(pairs, "__Secure-3PSIDTS");
}
} // namespace

void auth_set_session_state(AuthSessionState state)
{
    g_session_state.store(static_cast<int>(state), std::memory_order_relaxed);
}

AuthSessionState auth_session_state()
{
    return static_cast<AuthSessionState>(
        g_session_state.load(std::memory_order_relaxed));
}

bool auth_session_signed_out()
{
    return auth_session_state() == AuthSessionState::SignedOut;
}

void auth_reset_session_state()
{
    auth_set_session_state(AuthSessionState::Unknown);
}

void auth_note_server_logged_in(bool logged_in)
{
    auth_set_session_state(logged_in ? AuthSessionState::Valid
                                     : AuthSessionState::SignedOut);
}

std::string auth_file_path()
{
    if (const std::string env = env_value("P100_AUTH_FILE"); !env.empty())
        return env;
    return (std::filesystem::path(config_dir()) / "browser.json").string();
}

std::string auth_cookie_header()
{
    std::lock_guard<std::mutex> lock(g_auth_mutex);
    const std::string path = auth_file_path();
    std::string text, base_cookie, user_agent, signature;
    if (!load_state_locked(path, text, base_cookie, user_agent, signature))
        return {};
    return serialize_cookie_header(
        current_pairs_locked(path, signature, base_cookie));
}

bool auth_cookie_available()
{
    std::lock_guard<std::mutex> lock(g_auth_mutex);
    const std::string path = auth_file_path();
    std::string text, cookie, user_agent, signature;
    return load_state_locked(path, text, cookie, user_agent, signature);
}

bool cookie_merge_set_cookie(std::string &jar, const std::string &set_cookie)
{
    CookiePairs pairs = parse_cookie_header(jar);
    if (!apply_set_cookie(pairs, set_cookie))
        return false;
    jar = serialize_cookie_header(pairs);
    return true;
}

void auth_remember_set_cookies(const std::vector<std::string> &set_cookies,
                               const std::string &sent_cookie)
{
    if (set_cookies.empty())
        return;
    std::lock_guard<std::mutex> lock(g_auth_mutex);
    const std::string path = auth_file_path();
    std::string text, base_cookie, user_agent, signature;
    if (!load_state_locked(path, text, base_cookie, user_agent, signature))
        return;
    CookiePairs pairs = current_pairs_locked(path, signature, base_cookie);
    const CookiePairs sent_pairs = parse_cookie_header(sent_cookie);
    bool changed = false;
    for (const std::string &set_cookie : set_cookies)
    {
        const SetCookieParts parts = parse_set_cookie(set_cookie);
        if (!parts.valid)
            continue;
        if (!sent_cookie.empty())
        {
            std::string sent_value, current_value;
            const bool sent_has = find_pair(sent_pairs, parts.name, sent_value);
            const bool current_has = find_pair(pairs, parts.name, current_value);
            if (sent_has != current_has ||
                (sent_has && sent_value != current_value))
                continue;
        }
        changed = apply_persistent_set_cookie(pairs, set_cookie) || changed;
    }
    if (!changed)
        return;
    write_runtime_cookie(runtime_path_for(path), signature,
                         serialize_cookie_header(pairs));
}

int auth_parse_rotation_interval(const std::string &body)
{
    constexpr int kDefault = 600;
    constexpr int kMin = 60;
    constexpr int kMax = 7200;
    std::size_t pos = body.find("\"identity.hfcr\"");
    if (pos == std::string::npos)
        pos = body.find("identity.hfcr");
    if (pos == std::string::npos)
        return kDefault;
    pos = body.find_first_of(",:", pos);
    if (pos == std::string::npos)
        return kDefault;
    ++pos;
    while (pos < body.size() &&
           (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' ||
            body[pos] == '\n' || body[pos] == '"'))
        ++pos;
    std::size_t end = pos;
    while (end < body.size() && body[end] >= '0' && body[end] <= '9')
        ++end;
    if (end == pos)
        return kDefault;
    const long value = std::strtol(body.substr(pos, end - pos).c_str(), nullptr, 10);
    if (value < kMin || value > kMax)
        return kDefault;
    return static_cast<int>(value);
}

AuthRefreshResult auth_refresh_session()
{
    AuthRefreshResult out;
    std::unique_lock<std::mutex> refresh_lock(g_refresh_mutex, std::try_to_lock);
    if (!refresh_lock.owns_lock())
    {
        out.error = "rotation already running";
        out.next_interval_sec = 5;
        return out;
    }

    const std::string path = auth_file_path();
    std::string text, base_cookie, user_agent, signature;
    if (!load_state_locked(path, text, base_cookie, user_agent, signature))
    {
        out.error = "no stored browser cookies";
        out.rejected = true;
        out.next_interval_sec = 300;
        return out;
    }
    if (user_agent.empty())
        user_agent =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/157.0.0.0 Safari/537.36";

    const std::string state_path = rotation_state_path_for(path);
    RotationState state = load_rotation_state(state_path, signature);
    const long long now_epoch = (long long)std::time(nullptr);
    if (state.last_attempt > 0 && now_epoch >= state.last_attempt)
    {
        const int wait = rotation_wait_seconds(state);
        if (now_epoch < state.last_attempt + wait)
        {
            out.ok = true;
            out.error = "rotation throttled";
            out.next_interval_sec =
                (int)(state.last_attempt + wait - now_epoch);
            return out;
        }
    }

    CookiePairs pairs = current_pairs_locked(path, signature, base_cookie);
    if (!has_rotation_prerequisites(pairs))
    {
        out.error = "session cookies are incomplete";
        out.next_interval_sec = 300;
        return out;
    }
    const std::string before = persistent_psidts_signature(pairs);
    std::string rotate_cookie = rotation_cookie_header(pairs);
    if (rotate_cookie.empty())
    {
        out.error = "no rotateable session cookies";
        out.rejected = true;
        out.next_interval_sec = 300;
        return out;
    }

    const std::vector<HttpHeader> headers = {
        {"User-Agent", user_agent},
        {"Accept", "*/*"},
        {"Accept-Language", "en-US,en;q=0.9"},
        {"Origin", "https://accounts.youtube.com"},
        {"Referer", "https://accounts.youtube.com"},
    };
    const HttpResult res = http_post_json(
        "https://accounts.youtube.com/RotateCookies",
        "[000,\"-0000000000000000000\"]", headers, rotate_cookie);
    out.status = res.status;
    if (!res.ok || res.status != 200)
    {
        if (res.status == 401 || res.status == 403)
            out.rejected = true;
        out.error = res.error.empty()
                        ? "HTTP " + std::to_string(res.status)
                        : res.error;
        state.base = signature;
        state.last_attempt = now_epoch;
        state.rejections = std::min(12, state.rejections + 1);
        save_rotation_state(state_path, state);
        out.next_interval_sec =
            out.rejected ? 300 : rotation_wait_seconds(state);
        return out;
    }

    out.ok = true;
    out.next_interval_sec = auth_parse_rotation_interval(res.body);
    state.base = signature;
    state.last_attempt = now_epoch;
    state.interval_sec = out.next_interval_sec;
    state.rejections = 0;
    save_rotation_state(state_path, state);
    {
        std::lock_guard<std::mutex> lock(g_auth_mutex);
        std::string reloaded_text, reloaded_base, reloaded_ua, reloaded_sig;
        CookiePairs after = pairs;
        if (load_state_locked(path, reloaded_text, reloaded_base, reloaded_ua,
                              reloaded_sig))
            after = current_pairs_locked(path, reloaded_sig, reloaded_base);
        out.rotated = persistent_psidts_signature(after) != before;
    }
    if (out.rotated)
        auth_set_session_state(AuthSessionState::Valid);
    return out;
}
} // namespace native
