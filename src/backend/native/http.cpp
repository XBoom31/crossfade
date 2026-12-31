#include "http.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "auth_store.h"
#include "httplib.h"

namespace native
{
namespace
{
struct Url
{
    std::string scheme;
    std::string host;
    int port = 0;
    std::string path;
};

bool split_url(const std::string &url, Url &out)
{
    const std::size_t sep = url.find("://");
    if (sep == std::string::npos)
        return false;
    out.scheme = url.substr(0, sep);
    const std::size_t host_begin = sep + 3;
    const std::size_t path_begin = url.find('/', host_begin);
    std::string host_port =
        url.substr(host_begin, path_begin == std::string::npos ? std::string::npos
                                                               : path_begin - host_begin);
    out.path = path_begin == std::string::npos ? "/" : url.substr(path_begin);
    const std::size_t colon = host_port.find(':');
    if (colon != std::string::npos)
    {
        out.host = host_port.substr(0, colon);
        out.port = std::atoi(host_port.c_str() + colon + 1);
    }
    else
    {
        out.host = host_port;
        out.port = out.scheme == "https" ? 443 : 80;
    }
    return !out.host.empty();
}

std::string lower(std::string s)
{
    for (char &c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

bool is_auth_cookie_host(const std::string &host)
{
    const std::string h = lower(host);
    auto matches = [&](const char *domain) {
        const std::string d(domain);
        return h == d ||
               (h.size() > d.size() &&
                h.compare(h.size() - d.size(), d.size(), d) == 0 &&
                h[h.size() - d.size() - 1] == '.');
    };
    return matches("youtube.com") || matches("google.com");
}

httplib::Headers to_headers(const std::vector<HttpHeader> &headers,
                            const std::string &cookie_jar)
{
    httplib::Headers out;
    for (const HttpHeader &h : headers)
        out.emplace(h.name, h.value);
    if (!cookie_jar.empty())
        out.emplace("Cookie", cookie_jar);
    return out;
}

void collect_cookies(const httplib::Result &res, std::string &cookie_jar,
                     bool persist, const std::string &sent_cookie)
{
    if (!res)
        return;
    std::vector<std::string> rotated;
    for (const auto &h : res->headers)
    {
        if (lower(h.first) != "set-cookie")
            continue;
        if (cookie_merge_set_cookie(cookie_jar, h.second) && persist)
            rotated.push_back(h.second);
    }
    if (!rotated.empty())
        auth_remember_set_cookies(rotated, sent_cookie);
}

// One Client per scheme+host per thread; httplib reuses the socket while the
// server keeps the connection alive.
httplib::Client *client_for(const Url &u)
{
    thread_local std::map<std::string, std::unique_ptr<httplib::Client>> cache;
    const std::string key = u.scheme + "://" + u.host + ":" + std::to_string(u.port);
    auto it = cache.find(key);
    if (it != cache.end())
        return it->second.get();
#if defined(P100_HAVE_OPENSSL)
    auto cli = std::make_unique<httplib::Client>(
        (u.scheme == "https" ? "https://" : "http://") + u.host + ":" +
        std::to_string(u.port));
#else
    if (u.scheme == "https")
        return nullptr;
    auto cli = std::make_unique<httplib::Client>("http://" + u.host + ":" +
                                                 std::to_string(u.port));
#endif
    cli->set_connection_timeout(10, 0);
    cli->set_read_timeout(25, 0);
    cli->set_write_timeout(25, 0);
    cli->set_follow_location(true);
    cli->set_keep_alive(true);
    httplib::Client *raw = cli.get();
    cache.emplace(key, std::move(cli));
    return raw;
}

HttpResult finish(const std::chrono::steady_clock::time_point &start,
                  const httplib::Result &res, const char *what)
{
    HttpResult out;
    out.ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - start)
                 .count();
    if (!res)
    {
        out.error = std::string(what) + " failed: " + httplib::to_string(res.error());
        return out;
    }
    out.ok = true;
    out.status = res->status;
    out.body = res->body;
    out.bytes = out.body.size();
    if (out.status >= 400)
    {
        out.ok = false;
        out.error = "HTTP " + std::to_string(out.status);
    }
    return out;
}
} // namespace

bool http_available()
{
#if defined(P100_HAVE_OPENSSL)
    return true;
#else
    return false;
#endif
}

HttpResult http_get(const std::string &url, const std::vector<HttpHeader> &headers,
                    std::string &cookie_jar)
{
    HttpResult out;
    Url u;
    if (!split_url(url, u))
    {
        out.error = "bad url";
        return out;
    }
    httplib::Client *cli = client_for(u);
    if (!cli)
    {
        out.error = "no TLS client in this build";
        return out;
    }
    const auto start = std::chrono::steady_clock::now();
    const std::string sent_cookie = cookie_jar;
    auto res = cli->Get(u.path.c_str(), to_headers(headers, cookie_jar));
    out = finish(start, res, "GET");
    collect_cookies(res, cookie_jar, is_auth_cookie_host(u.host), sent_cookie);
    return out;
}

ProbeResult probe_stream_url_detail(const std::string &url)
{
    ProbeResult out;
    Url u;
    if (!split_url(url, u))
    {
        out.error = "bad url";
        return out;
    }
#if !defined(P100_HAVE_OPENSSL)
    if (u.scheme == "https")
    {
        out.error = "no TLS client in this build";
        return out;
    }
#endif
    // Dedicated short-timeout client: a probe must never hold up the
    // foreground play path or inherit a stale keep-alive socket from another
    // request thread.
    httplib::Client cli((u.scheme == "https" ? "https://" : "http://") + u.host +
                        ":" + std::to_string(u.port));
    cli.set_connection_timeout(3, 0);
    cli.set_read_timeout(6, 0);
    cli.set_write_timeout(6, 0);
    cli.set_follow_location(true);
    httplib::Headers headers;
    // Match mpv/FFmpeg's initial open: an open-ended Range. Some googlevideo
    // clients (VISIONOS/ANDROID_VR) answer a bounded range with 206 but reject
    // this exact request with 403, so a bounded probe gives false positives.
    headers.emplace("Range", "bytes=0-");
    headers.emplace("User-Agent",
                    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
                    "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36");
    headers.emplace("Referer", "https://www.youtube.com/");
    // Only the response headers matter: abort before downloading the stream.
    auto res = cli.Get(u.path.c_str(), headers,
                       [&](const httplib::Response &response) {
                           out.status = response.status;
                           return false;
                       },
                       [](const char *, size_t) { return true; });
    out.ok = (out.status == 206 || out.status == 200);
    if (out.ok)
        return out;
    if (out.status > 0)
    {
        out.error = "HTTP " + std::to_string(out.status);
        return out;
    }
    out.network_error = true;
    out.error = res ? "request failed" : httplib::to_string(res.error());
    if (out.error.empty())
        out.error = "request failed";
    return out;
}

bool probe_stream_url(const std::string &url)
{
    return probe_stream_url_detail(url).ok;
}

HttpResult http_post_json(const std::string &url, const std::string &body,
                          const std::vector<HttpHeader> &headers,
                          std::string &cookie_jar)
{
    HttpResult out;
    Url u;
    if (!split_url(url, u))
    {
        out.error = "bad url";
        return out;
    }
    httplib::Client *cli = client_for(u);
    if (!cli)
    {
        out.error = "no TLS client in this build";
        return out;
    }
    httplib::Headers h = to_headers(headers, cookie_jar);
    h.emplace("Content-Type", "application/json");
    const auto start = std::chrono::steady_clock::now();
    const std::string sent_cookie = cookie_jar;
    auto res = cli->Post(u.path.c_str(), h, body, "application/json");
    out = finish(start, res, "POST");
    collect_cookies(res, cookie_jar, is_auth_cookie_host(u.host), sent_cookie);
    return out;
}
} // namespace native
