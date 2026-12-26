#include "discord_rpc.h"

#include "json_util.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef P100_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#define discord_getpid _getpid
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>
#define discord_getpid getpid
#endif

// Discord IPC frames: 4-byte little-endian opcode, 4-byte little-endian
// payload length, then the JSON payload. Op 0 = handshake, op 1 = frame
// (SET_ACTIVITY), op 2 = close.
namespace
{
constexpr int OP_HANDSHAKE = 0;
constexpr int OP_FRAME = 1;

#ifdef P100_WINDOWS
using ipc_handle = HANDLE;
const ipc_handle kIpcInvalid = INVALID_HANDLE_VALUE;
#else
using ipc_handle = int;
constexpr ipc_handle kIpcInvalid = -1;
#endif

bool read_full(ipc_handle fd, void *buf, size_t n)
{
    auto *p = (uint8_t *)buf;
#ifdef P100_WINDOWS
    while (n > 0)
    {
        DWORD got = 0;
        const DWORD want = (DWORD)(n > 65536 ? 65536 : n);
        if (!ReadFile(fd, p, want, &got, nullptr) || got == 0)
            return false;
        p += got;
        n -= got;
    }
#else
    while (n > 0)
    {
        ssize_t r = recv(fd, p, n, 0);
        if (r <= 0)
            return false;
        p += r;
        n -= (size_t)r;
    }
#endif
    return true;
}

bool write_full(ipc_handle fd, const void *buf, size_t n)
{
    auto *p = (const uint8_t *)buf;
#ifdef P100_WINDOWS
    while (n > 0)
    {
        DWORD wrote = 0;
        const DWORD want = (DWORD)(n > 65536 ? 65536 : n);
        if (!WriteFile(fd, p, want, &wrote, nullptr) || wrote == 0)
            return false;
        p += wrote;
        n -= wrote;
    }
#else
    while (n > 0)
    {
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
        if (r <= 0)
            return false;
        p += r;
        n -= (size_t)r;
    }
#endif
    return true;
}

void close_ipc(ipc_handle fd)
{
#ifdef P100_WINDOWS
    if (fd != kIpcInvalid)
        CloseHandle(fd);
#else
    if (fd != kIpcInvalid)
        close(fd);
#endif
}

bool send_frame(ipc_handle fd, int op, const std::string &payload)
{
    uint8_t header[8];
    uint32_t op_le = (uint32_t)op;
    uint32_t len_le = (uint32_t)payload.size();
    memcpy(header, &op_le, 4);
    memcpy(header + 4, &len_le, 4);
    if (!write_full(fd, header, 8))
        return false;
    if (!payload.empty() && !write_full(fd, payload.data(), payload.size()))
        return false;
    return true;
}

// Consume one frame (used for the READY reply); false on EOF.
bool skip_frame(ipc_handle fd)
{
    uint8_t header[8];
    if (!read_full(fd, header, 8))
        return false;
    uint32_t len;
    memcpy(&len, header + 4, 4);
    while (len > 0)
    {
        uint8_t scratch[512];
        size_t chunk = len < sizeof(scratch) ? len : sizeof(scratch);
        if (!read_full(fd, scratch, chunk))
            return false;
        len -= (uint32_t)chunk;
    }
    return true;
}

ipc_handle connect_discord_socket()
{
#ifdef P100_WINDOWS
    for (int i = 0; i < 10; ++i)
    {
        const std::string path = "\\\\.\\pipe\\discord-ipc-" + std::to_string(i);
        HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE)
            return h;
    }
    return kIpcInvalid;
#else
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    std::string base;
    if (runtime && *runtime)
        base = runtime;
    else
    {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "/run/user/%d", (int)getuid());
        base = tmp;
    }
    for (int i = 0; i < 10; ++i)
    {
        std::string path = base + "/discord-ipc-" + std::to_string(i);
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0)
            continue;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (path.size() >= sizeof(addr.sun_path))
        {
            close(fd);
            return -1;
        }
        strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        if (connect(fd, (const sockaddr *)&addr, sizeof(addr)) == 0)
            return fd;
        close(fd);
    }
    return kIpcInvalid;
#endif
}

std::mutex g_mutex;
std::condition_variable g_cv;
DiscordPresence g_presence;
bool g_presence_dirty = false;
uint64_t g_update_seq = 0;
std::atomic<bool> g_running{false};
std::string g_client_id;

std::string json_escape(const std::string &s)
{
    return jsonutil::escape(s);
}

std::string build_activity_payload(const DiscordPresence &p, long nonce)
{
    char nonce_buf[32];
    snprintf(nonce_buf, sizeof(nonce_buf), "p100-%ld", nonce);
    std::string payload = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" +
                          std::to_string((int)discord_getpid()) + ",\"activity\":";
    if (!p.active || p.title.empty())
    {
        payload += "null";
    }
    else
    {
        payload += "{\"type\":2,\"status_display_type\":2";
        payload += ",\"details\":\"" + json_escape(p.title) + "\"";
        if (!p.artist.empty())
            payload += ",\"state\":\"" + json_escape(p.artist) + "\"";
        if (p.start_ts > 0 && p.end_ts > p.start_ts)
            payload += ",\"timestamps\":{\"start\":" + std::to_string(p.start_ts) +
                       ",\"end\":" + std::to_string(p.end_ts) + "}";
        const std::string large_image =
            !p.image_url.empty() ? p.image_url : std::string("crossfade");
        payload += ",\"assets\":{\"large_image\":\"" + json_escape(large_image) + "\"";
        if (!p.album.empty())
            payload += ",\"large_text\":\"" + json_escape(p.album) + "\"";
        payload += "}";
        payload += ",\"instance\":true}";
    }
    payload += "},\"nonce\":\"" + std::string(nonce_buf) + "\"}";
    return payload;
}

void discord_worker()
{
    long nonce = 0;
    int fail_streak = 0;
    for (;;)
    {
        std::string client_id;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            client_id = g_client_id;
        }
        // An empty client id disables the integration; keep polling in case
        // the user pastes one in Settings while we're running.
        if (client_id.empty())
        {
            std::unique_lock<std::mutex> lock(g_mutex);
            g_cv.wait_for(lock, std::chrono::seconds(10),
                          [] { return !g_client_id.empty(); });
            if (g_client_id.empty())
            {
                g_presence_dirty = false;
                continue;
            }
            std::lock_guard<std::mutex> lock2(g_mutex);
            client_id = g_client_id;
        }
        ipc_handle fd = connect_discord_socket();
        if (fd == kIpcInvalid)
        {
            // Discord isn't running (or not installed): back off and retry,
            // so it picks up automatically when the user starts it.
            if (++fail_streak > 4)
                fail_streak = 4;
            int backoff_s = (1 << fail_streak); // 2,4,8,16
            std::unique_lock<std::mutex> lock(g_mutex);
            g_cv.wait_for(lock, std::chrono::seconds(backoff_s), [&] {
                return g_client_id != client_id;
            });
            continue;
        }
        fail_streak = 0;

        std::string handshake = "{\"v\":1,\"client_id\":\"" + json_escape(client_id) + "\"}";
        if (!send_frame(fd, OP_HANDSHAKE, handshake) || !skip_frame(fd))
        {
            close_ipc(fd);
            std::unique_lock<std::mutex> lock(g_mutex);
            g_cv.wait_for(lock, std::chrono::seconds(2), [&] {
                return g_client_id != client_id;
            });
            continue;
        }

        // Connected: send the current presence immediately after connecting
        // (so a Discord restart restores the track without waiting for the
        // heartbeat), debounce bursts of updates, then heartbeat every 15 s
        // while idle (Discord clears the presence after ~60 s without a beat).
        constexpr auto kDebounce = std::chrono::milliseconds(180);
        bool first_send = true;
        long long last_beat = 0;
        for (;;)
        {
            DiscordPresence p;
            bool beat = false;
            {
                std::unique_lock<std::mutex> lock(g_mutex);
                if (!first_send && !g_presence_dirty &&
                    !g_cv.wait_for(lock, std::chrono::seconds(15), [&] {
                        return g_presence_dirty || g_client_id.empty() ||
                               g_client_id != client_id;
                    }))
                {
                    beat = true;
                }
                // Coalesce rapid changes (skipping, seeking): wait until no
                // newer presence arrives for one debounce interval, then send
                // whatever the latest state is.
                if (g_presence_dirty)
                {
                    while (g_presence_dirty && !g_client_id.empty() &&
                           g_client_id == client_id)
                    {
                        const uint64_t seq = g_update_seq;
                        const bool newer = g_cv.wait_for(lock, kDebounce, [&] {
                            return g_update_seq != seq || g_client_id.empty() ||
                                   g_client_id != client_id;
                        });
                        if (!newer)
                            break;
                    }
                }
                p = g_presence;
                g_presence_dirty = false;
                first_send = false;
            }
            long long now = (long long)time(nullptr);
            if (beat && now - last_beat < 15)
                continue;
            std::string payload = build_activity_payload(p, ++nonce);
            if (!send_frame(fd, OP_FRAME, payload) || !skip_frame(fd))
                break; // socket broke: reconnect
            last_beat = now;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (g_client_id.empty() || g_client_id != client_id)
                    break; // toggled off or id changed: reconnect/clear
            }
        }
        close_ipc(fd);
    }
}

} // namespace

void discord_rpc_start(const std::string &client_id)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_running.load() && g_client_id == client_id)
        return;
    if (g_running.load())
    {
        // Restart with a different client id: the old worker clears its
        // presence and reconnects with the new id (an empty id parks it).
        g_client_id = client_id;
        if (client_id.empty())
        {
            g_presence.active = false;
            g_presence_dirty = true;
        }
        g_cv.notify_all();
        return;
    }
    g_client_id = client_id;
    if (client_id.empty())
        return;
    g_running.store(true);
    std::thread(discord_worker).detach();
}

void discord_rpc_update(const DiscordPresence &presence)
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_presence = presence;
        g_presence_dirty = true;
        ++g_update_seq;
    }
    g_cv.notify_all();
}

void discord_rpc_stop()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_client_id.clear();
    g_presence = DiscordPresence{};
    g_presence_dirty = true;
    g_cv.notify_all();
}
