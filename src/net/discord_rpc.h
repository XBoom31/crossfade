#pragma once
#include <cstdlib>
#include <string>

// Music-player Rich Presence: SET_ACTIVITY type 2 (Listening) with progress
// timestamps while playing, and activity:null on pause. Updates are
// debounced/coalesced in the worker; a missing or restarting Discord client
// never blocks the app and reconnects in the background.
//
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
