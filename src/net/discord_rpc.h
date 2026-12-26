#pragma once
#include <cstdlib>
#include <string>

// Minimal Discord Rich Presence client (raw IPC: Unix socket on Linux,
// named pipe `\\.\pipe\discord-ipc-N` on Windows). The worker connects to a
// running Discord client, pushes presence updates and keeps the 15-second
// heartbeat; every call is non-blocking and failures are silent (Discord may
// simply not be running).

struct DiscordPresence
{
    bool active = false; // false clears the presence
    std::string title;
    std::string artist;
    std::string album;
    std::string image_url; // album art URL; Discord proxies external images
    long long start_ts = 0; // unix seconds; 0 omits timestamps
    long long end_ts = 0;
};

// Public Discord application id (not a secret). Configure one at build time
// with -DCROSSFADE_DISCORD_CLIENT_ID=<id> so users never have to paste one;
// P100_DISCORD_CLIENT_ID can still override it for development.
#ifndef CROSSFADE_DISCORD_CLIENT_ID
#define CROSSFADE_DISCORD_CLIENT_ID ""
#endif
inline constexpr const char *kDefaultDiscordClientId = CROSSFADE_DISCORD_CLIENT_ID;

inline bool discord_rpc_configured()
{
    const char *env = std::getenv("P100_DISCORD_CLIENT_ID");
    return (env && *env) || kDefaultDiscordClientId[0] != '\0';
}

// Start/stop the worker. An empty client_id disables the integration.
void discord_rpc_start(const std::string &client_id);

// Update the presence shown while playing. Safe from any thread.
void discord_rpc_update(const DiscordPresence &presence);

// Clear the presence and stop reconnecting (the worker parks until start()).
void discord_rpc_stop();
