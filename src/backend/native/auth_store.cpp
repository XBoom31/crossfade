#include "auth_store.h"

#include "atomic_file.h"
#include "http.h"
#include "json_value.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

bool set_cookie_deletes(const std::string &value, const std::string &attrs)
{
    if (value.empty())
        return true;
    const std::string lowered = lower(attrs);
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

bool apply_set_cookie(CookiePairs &pairs, const std::string &set_cookie)
{
    const std::size_t semi = set_cookie.find(';');
    const std::string pair = set_cookie.substr(0, semi);
    const std::string attrs =
        semi == std::string::npos ? std::string() : set_cookie.substr(semi + 1);
    const std::size_t eq = pair.find('=');
    if (eq == std::string::npos || eq == 0)
        return false;
    const std::string name = trim_ws(pair.substr(0, eq));
    const std::string value = trim_ws(pair.substr(eq + 1));
    if (name.empty())
        return false;

    if (set_cookie_deletes(value, attrs))
        return remove_pair(pairs, name);

    for (CookiePair &p : pairs)
    {
        if (p.first == name)
        {
            if (p.second == value)
                return false;
            p.second = value;
            return true;
        }
    }
    pairs.emplace_back(name, value);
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
    std::string active = base_cookie;
    std::string runtime;
    if (read_runtime_cookie(runtime_path_for(auth_path), signature, runtime))
        active = runtime;
    return parse_cookie_header(active);
}
} // namespace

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
    std::string runtime;
    if (read_runtime_cookie(runtime_path_for(path), signature, runtime))
        return runtime;
    return base_cookie;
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

std::string set_cookie_name(const std::string &set_cookie)
{
    const std::size_t semi = set_cookie.find(';');
    const std::string pair = set_cookie.substr(0, semi);
    const std::size_t eq = pair.find('=');
    if (eq == std::string::npos || eq == 0)
        return {};
    return trim_ws(pair.substr(0, eq));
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
        if (!sent_cookie.empty())
        {
            const std::string name = set_cookie_name(set_cookie);
            if (name.empty())
                continue;
            std::string sent_value, current_value;
            const bool sent_has = find_pair(sent_pairs, name, sent_value);
            const bool current_has = find_pair(pairs, name, current_value);
            if (sent_has != current_has ||
                (sent_has && sent_value != current_value))
                continue;
        }
        changed = apply_set_cookie(pairs, set_cookie) || changed;
    }
    if (!changed)
        return;
    write_runtime_cookie(runtime_path_for(path), signature,
                         serialize_cookie_header(pairs));
}

bool auth_refresh_session(std::string *error)
{
    std::unique_lock<std::mutex> refresh_lock(g_refresh_mutex,
                                              std::try_to_lock);
    if (!refresh_lock.owns_lock())
        return false;

    std::string user_agent;
    {
        std::lock_guard<std::mutex> lock(g_auth_mutex);
        const std::string path = auth_file_path();
        std::string text, cookie, signature;
        if (!load_state_locked(path, text, cookie, user_agent, signature))
        {
            if (error)
                *error = "no stored browser cookies";
            return false;
        }
    }
    std::string cookie = auth_cookie_header();
    if (cookie.empty())
    {
        if (error)
            *error = "no stored browser cookies";
        return false;
    }
    if (user_agent.empty())
        user_agent =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
            "(KHTML, like Gecko) Chrome/157.0.0.0 Safari/537.36";

    std::vector<HttpHeader> rotate_headers = {
        {"User-Agent", user_agent},
        {"Accept", "*/*"},
        {"Accept-Language", "en-US,en;q=0.9"},
        {"Origin", "https://accounts.youtube.com"},
        {"Referer", "https://accounts.youtube.com/"},
    };
    std::string jar = cookie;
    // Same rotating-cookie call the browser makes. Failures are best effort:
    // the page load below still refreshes whatever YouTube returns.
    http_post_json("https://accounts.youtube.com/RotateCookies",
                   "[000,\"-0000000000000000000\"]", rotate_headers, jar);

    cookie = auth_cookie_header();
    if (!cookie.empty())
        jar = cookie;
    std::vector<HttpHeader> page_headers = {
        {"User-Agent", user_agent},
        {"Accept",
         "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8"},
        {"Accept-Language", "en-US,en;q=0.9"},
    };
    const HttpResult page =
        http_get("https://www.youtube.com/", page_headers, jar);
    if (!page.ok)
    {
        if (error)
            *error = page.error.empty() ? "HTTP " + std::to_string(page.status)
                                        : page.error;
        return false;
    }
    return true;
}
} // namespace native
