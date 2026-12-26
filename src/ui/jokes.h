#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Central copy bank for deadpan UI flavour text. Every random line in the app
// is pulled from here. `jokes::pick(key, group, table)` keeps a choice stable
// for an exact key (so redraws, hover, filtering and playback ticks never
// flicker), while callers put the visit / item / request token into `key` so a
// later appearance in the same long session rolls a fresh line. `group`
// prevents the same line from appearing twice in a row.
namespace jokes
{
inline const std::string &pick(const std::string &key, const char *group,
                               const char *const *lines, std::size_t count)
{
    struct Choice
    {
        std::string text;
        uint64_t used = 0;
    };
    static std::mt19937 rng(
        (unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
    static std::unordered_map<std::string, Choice> chosen;
    static uint64_t tick = 0;
    auto found = chosen.find(key);
    if (found != chosen.end())
    {
        found->second.used = ++tick;
        return found->second.text;
    }
    std::size_t idx = count ? (std::size_t)(rng() % count) : 0;
    static std::unordered_map<std::string, std::size_t> last;
    auto last_it = last.find(group ? group : "");
    if (count > 1 && last_it != last.end() && idx == last_it->second)
        idx = (idx + 1 + (std::size_t)(rng() % (count - 1))) % count;
    if (group)
        last[group] = idx;
    const char *text = count ? lines[idx] : "";
    // Epoch-scoped keys accumulate over a long session; keep the stable map
    // bounded by dropping the least recently used quarter.
    if (chosen.size() >= 2048)
    {
        std::vector<std::pair<uint64_t, std::string>> old;
        old.reserve(chosen.size());
        for (const auto &it : chosen)
            old.emplace_back(it.second.used, it.first);
        const std::size_t drop = old.size() / 4;
        std::nth_element(old.begin(), old.begin() + (std::ptrdiff_t)drop,
                         old.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        for (std::size_t i = 0; i < drop; ++i)
            chosen.erase(old[i].second);
    }
    Choice entry;
    entry.text = text ? text : "";
    entry.used = ++tick;
    return chosen.emplace(key, std::move(entry)).first->second.text;
}

template <std::size_t N>
inline const std::string &pick(const std::string &key, const char *group,
                               const char *const (&lines)[N])
{
    return pick(key, group, lines, N);
}

// Playlist hero fallback subtitles (also used when a playlist has no custom
// description).
inline constexpr const char *kPlaylistSubtitles[] = {
    // Spicy / after-midnight vibes
    "songs to have sex to",
    "music for bad ideas in the backseat",
    "for when the LEDs turn red",
    "officially classified as bedroom contraband",
    "definitely not for Sunday dinner",
    "strictly after midnight activities",
    "music to ruin your sleep schedule on purpose",
    "soundtrack to a walk of shame",
    "for texting 'u up?' with undue confidence",
    "dangerously horny basslines",
    "clothes optional, subwoofer mandatory",
    "things get weird past track 3",

    // Hyper-specific unhinged scenarios
    "fighting god in a Lidl parking lot",
    "doing 140 km/h on a slightly sketchy highway",
    "staring dramatically out a rain-streaked bus window",
    "pretending your life is an A24 movie",
    "committing mild tax fraud to this bassline",
    "dissociating in the frozen food aisle",
    "crying in the club, professionally",
    "walking home at 4 AM like a final boss",
    "escaping an imaginary SWAT team on foot",
    "shower concert (sold-out arena in your head)",
    "pacing the kitchen while dinner burns",
    "staring at the ceiling until the sun comes up",
    "speedrunning an entire identity crisis",
    "main character energy, side character budget",
    "drifting a shopping cart through aisle 6",
    "rehearsing fake arguments you'll definitely win",
    "making eye contact with the void",
    "losing a staring contest with your fridge at 2 AM",
    "driving nowhere specifically, aggressively",
    "explaining the lore to someone who didn't ask",

    // Claude-thinking-style absurd statuses
    "marinating in questionable choices",
    "simmering in pure chaos",
    "fermenting the vibes",
    "pondering the drop",
    "consulting the bassline",
    "overthinking a text you already sent",
    "dissolving gently into the reverb",
    "calibrating the emotional damage",
    "buffering a single brain cell",
    "excavating buried feelings",
    "unraveling politely",
    "stewing in nostalgia you never lived",
    "percolating mild delusions",
    "assembling vibes with no instruction manual",
    "contemplating the void at 128 BPM",
    "negotiating with the algorithm",
    "distilling pure audacity",
    "summoning questionable memories",
    "reheating 2012 club energy",
    "tuning the audacity dial to 11",

    // Deadpan roasts & aux-cord humor
    "banned from the family aux",
    "do not play in front of your mom",
    "your therapist would ask follow-up questions",
    "zero cohesion, maximum confidence",
    "genre: whatever was wrong with me that week",
    "no thoughts, just kick drums",
    "strictly no witnesses",
    "legally distinct from good taste",
    "probably illegal in two jurisdictions",
    "scientifically impossible to explain to coworkers",
    "shameful bangers only",
    "earworms with a criminal record",
    "plays great at regrettable volumes",
    "shuffle at your own liability",
    "mp3 compression builds character",
    "headphones strongly advised",
    "certified headphone-bleed material",
    "half masterpiece, half fever dream",
    "definitely a phase (going on year 6)",
    "emotional support noise",
    "suspiciously specific energy",
    "not endorsed by any sane person",
    "for ears that have stopped caring",
    "vibes held together with duct tape",
    "skip nothing, regret everything",
    "one normal song away from chaos",
    "somehow works in any mood",
    "your neighbors definitely know these lyrics",
    "better than going to bed on time",
    "the neighbors called, they want it louder",
    "probably shouldn't have pressed play",
    "100% pure, unfiltered delusion",
    "if this plays on speakers, run",
    "curated by sleep deprivation",
    "the aux cord stays with me",

    // Extra unhinged additions
    "soundtrack for overthinking a thumbs-up",
    "certified bad influence with good bass",
    "for dancing like nobody's watching (they are)",
    "emotional damage, now in lossless",
    "committing crimes in 4/4 time",
    "an unstable amount of confidence",
    "for staring at the microwave",
    "music to reorganize your entire life to",
    "running late but spiritually early",
    "for when the group chat goes quiet",
    "aggressively soft launch",
    "3 AM decisions, professionally scored",
    "for romanticizing a convenience store",
    "lip-syncing like rent is due",
    "suspiciously upbeat about the apocalypse",
    "folders neatly labeled 'misc'",
    "for pretending you know the words",
    "playing this instead of therapy",
    "the bassline has a fake ID",
    "certified kitchen-floor choreography",
    "for making a sandwich like it's a heist",
    "emotional support bad decisions",
    "unreasonable confidence in a playlist",
    "for staring out the window in slow motion",
    "do not operate heavy machinery (or do)",
    "a healthy amount of unwell",
    "for dramatically putting on sunglasses indoors",
    "curated by a raccoon with taste",
    "peak behavior, questionable timing",
    "you had to be there (you weren't)",
};
inline constexpr std::size_t kPlaylistSubtitleCount =
    sizeof(kPlaylistSubtitles) / sizeof(kPlaylistSubtitles[0]);

// Page-heading taglines
inline constexpr const char *kDownloadTaglines[] = {
    "files on your computer, emotionally unavailable",
    "offline and legally unbothered",
    "your little bunker of bangers",
    "stored locally, judging locally",
    "works when the Wi-Fi doesn't",
    "downloads: the introvert's streaming service",
    "cached, cherished, slightly hoarded",
    "zero buffering, maximum hoarding",
    "a folder with main character energy",
    "your emergency dopamine reserve",
    "offline mode for online personalities",
    "music that cannot be taken away (unless you delete it)",
};
inline constexpr const char *kRadioTaglines[] = {
    "algorithm-approved chaos",
    "endless stations, finite patience",
    "tuned in, zoned out",
    "radio for people who overthink shuffle",
    "seeded by your mistakes",
    "playing what you didn't know you needed",
    "the algorithm is winging it too",
    "a station with no chill and no ads",
    "broadcasting from your questionable taste",
    "looping your personality back at you",
    "signal strength: emotionally available",
    "your recent listening, weaponized",
};
inline constexpr const char *kLikedTaglines[] = {
    "songs you love, allegedly",
    "red hearts, zero regrets",
    "your greatest hits according to you",
    "curated by your own thumbs",
    "proof you have feelings",
    "liked at 2 AM, loved forever",
    "your taste, pressed between glass",
    "a museum of your best impulses",
    "songs you'd defend in court",
    "all killer, no skipped",
};
inline constexpr const char *kHistoryTaglines[] = {
    "recently played, publicly deniable",
    "a trail of questionable decisions",
    "your autoplay with receipts",
    "recently played, progressively weirder",
    "evidence of your listening habits",
    "no notes, just playback",
    "your week in musical choices",
    "the soundtrack of your procrastination",
    "recently played (no alibis)",
    "past you says hi",
};
inline constexpr const char *kYouTubeTaglines[] = {
    "your account, your playlists, your problem",
    "YouTube Music with a guest pass",
    "account playlists, lightly supervised",
    "your subscriptions, now with a pulse",
    "YouTube's playlists, local attitude",
    "synced somewhere in the cloud",
    "cloud music, grounded locally",
    "playlist archaeology from your account",
};
inline constexpr const char *kAlbumsTaglines[] = {
    "saved albums, zero shelf space",
    "your digital record store",
    "albums you swore you'd revisit",
    "cover art you can't stop touching",
    "a shelf that doesn't need dusting",
    "finished albums, unfinished business",
    "stored in the cloud, neglected here",
    "a perfectly organized pile of maybes",
    "saved for later, like a reasonable person",
    "wall-to-wall cover crushes",
};
inline constexpr const char *kArtistsTaglines[] = {
    "people you follow for the chorus",
    "artists you'd fight for",
    "saved singers, questionable loyalty",
    "the people behind the earworms",
    "a contact list for your eardrums",
    "artists who owe you rent",
    "people you find suspiciously relatable",
    "your favorites, under observation",
    "starred, saved, slightly parasocial",
    "your musical extended family",
};
inline constexpr const char *kPodcastsTaglines[] = {
    "episodes you'll definitely finish",
    "talk talk talk with headphones",
    "shows for pretending you're productive",
    "podcasts: longform procrastination",
    "saved shows, pending listening",
    "talking heads for long walks",
    "plays at 1.5x, feels at 1x",
    "episodes longer than your commute",
    "podcasts stored for a future version of you",
    "shows you keep meaning to start",
};
inline constexpr const char *kStatsTaglines[] = {
    "numbers that know too much",
    "your listening habits, exposed",
    "data with judgmental eyebrows",
    "stats: your musical receipts",
    "quantified chaos, mostly accurate",
    "your plays, permanently recorded",
    "numbers that don't forget",
    "a mirror made of listening history",
    "the spreadsheet of your soul",
    "proof of every questionable repeat",
    "your listening report card",
    "statistically, you contain multitudes",
};
inline constexpr const char *kQueueTaglines[] = {
    "songs queued, decisions pending",
    "Up Next: the waiting room",
    "playback queue, lightly controlled",
    "tracks waiting for their turn",
    "a line-up with no patience",
    "next up: your previous decisions",
    "the queue never ends (sorry)",
    "on deck: chaos by appointment",
    "pending plays, zero group chat",
    "songs standing in line politely",
};
inline constexpr const char *kSettingsTaglines[] = {
    "knobs and switches, minimal regret",
    "tune the vibes, break nothing",
    "preferences: the final frontier",
    "make it yours, no user manual",
    "settings: because defaults are a suggestion",
    "change the dials, keep the chaos",
    "configurable chaos, responsibly made",
    "options for your specific weirdness",
    "the cockpit of your music cave",
    "knobs for every mood",
};
inline constexpr const char *kPartyTaglines[] = {
    "group listening with extra steps",
    "the aux cord, but democratic",
    "party queue, minimal anarchy",
    "friends in the playlist, not the kitchen",
    "shared stereo, shared delusions",
    "watch the queue descend into chaos",
    "party mode: no one leaves unchanged",
    "guest requests, host vetoes",
    "music by committee, somehow working",
    "a party with a guest list and a queue",
};

// Empty-state subtitles
inline constexpr const char *kEmptyDownloads[] = {
    "not a single track has moved in yet",
    "your offline bunker is suspiciously empty",
    "the download button is right there, taunting you",
    "zero files, infinite intentions",
    "this is where the hoarding starts",
    "your emergency playlist currently has no survivors",
};
inline constexpr const char *kEmptyLiked[] = {
    "the heart button remains undefeated",
    "not even one guilty pleasure yet",
    "your taste is currently a blank canvas",
    "no loves given, none taken",
    "the heart icon is getting restless",
    "you can't break the algorithm's heart if you don't press it",
};
inline constexpr const char *kEmptyHistory[] = {
    "you've listened to nothing (allegedly)",
    "your playback history is in witness protection",
    "no songs, no regrets, no data",
    "the past is empty and suddenly very quiet",
    "play something and we'll start keeping receipts",
    "a clean slate, deeply suspicious",
};
inline constexpr const char *kEmptySearch[] = {
    "the void returned zero results",
    "nothing matched, not even the weird stuff",
    "try shorter words, longer vibes",
    "the search bar shrugs",
    "no tracks, just thoughts",
    "you asked the internet and it said 'hm'",
    "maybe try a spelling that exists",
    "the algorithm has left the chat",
};
inline constexpr const char *kEmptyPlaylists[] = {
    "not a single track has wandered in",
    "this playlist is a blank canvas with a title",
    "fresh playlist smell, no songs yet",
    "the queue of one (empty) starts here",
    "ready for a track drop whenever you are",
    "an empty playlist walks into a bar",
};
inline constexpr const char *kEmptyAlbums[] = {
    "your digital shelf is feeling minimalist",
    "no albums saved, plenty of room",
    "the record store is closed for now",
    "save an album and we'll pretend it was always here",
    "empty shelves, untapped chaos",
    "nothing on the shelf but potential",
};
inline constexpr const char *kEmptyArtists[] = {
    "no artists saved, no parasocial attachments yet",
    "your musical address book is blank",
    "nobody's on the roster yet",
    "go find someone worth obsessing over",
    "the green room is currently empty",
    "not a single artist has made the cut",
};
inline constexpr const char *kEmptyPodcasts[] = {
    "the microphone is on but nobody's talking",
    "no podcasts found, try a different rabbit hole",
    "the talky corner is quiet for now",
    "episodes? haven't heard of them",
    "this search returned pure dead air",
    "the podcast gods are on a break",
};
inline constexpr const char *kEmptyPodcastShows[] = {
    "no shows saved; the subscribe button is lonely",
    "your podcast library is suspiciously silent",
    "no shows on the shelf yet",
    "find a show and press save to make it official",
    "the podcast shelf has room for a few bad decisions",
    "not a single 'you've got to listen to this' yet",
};
inline constexpr const char *kEmptyEpisodes[] = {
    "this show has no episodes, audibly shrugs",
    "the host went quiet and never came back",
    "zero episodes, infinite show notes",
    "the episode list is doing its best",
    "just intro music and then nothing",
    "no episodes here; maybe they're shy",
};
inline constexpr const char *kEmptyRadio[] = {
    "the station has left the building",
    "no signal, just vibes and static",
    "radio silence, but make it intentional",
    "play a track and we'll invent a station",
    "the frequency is currently a rumour",
    "the DJ stepped out for a smoke",
};
inline constexpr const char *kEmptyStats[] = {
    "the numbers are waiting for a reason to exist",
    "play something and make the spreadsheet happy",
    "currently 100% mystery, 0% plays",
    "your listening report card is suspiciously blank",
    "data pending, chaos not yet quantified",
    "no plays yet; even the charts are curious",
};
inline constexpr const char *kEmptyYouTube[] = {
    "your account playlists are elsewhere",
    "select a playlist before the suspense builds",
    "this playlist is empty and slightly dramatic",
    "nothing synced, nothing spoiled",
    "the YouTube shelf is giving minimalist",
    "no tracks here, only potential",
};
inline constexpr const char *kEmptyGeneric[] = {
    "there is absolutely nothing here, and we respect it",
    "the interface is clean, almost suspiciously so",
    "press something; anything could happen",
    "this space intentionally left chaotic",
    "nothing to see yet, plenty to play later",
    "the vibes are loading, hang tight",
};
inline constexpr const char *kEmptyQueue[] = {
    "tracks you add will play next (eventually)",
    "the queue is a blank page with good intentions",
    "nothing waiting, no pressure",
    "Up Next is currently a rumour",
    "the waiting room is empty",
    "add a banger and start a line",
};

// Loading / searching flavour
inline constexpr const char *kLoadingLines[] = {
    "consulting the bassline",
    "buffering a single brain cell",
    "negotiating with the algorithm",
    "gathering questionable choices",
    "warming up the vibes",
    "unraveling politely",
    "asking the internet for directions",
    "summoning tracks from the void",
    "percolating mild delusions",
    "distilling pure audacity",
    "excavating buried bangers",
    "making eye contact with the void",
};
inline constexpr const char *kSearchingLines[] = {
    "looking under the couch cushions",
    "asking the algorithm nicely",
    "shaking the internet for answers",
    "searching high and slightly lower",
    "interrogating the search index",
    "digging through the digital glovebox",
    "following breadcrumbs and basslines",
    "combing the cloud with a tiny comb",
    "trying the other search dimension",
    "checking behind the firewall for clues",
};
inline constexpr const char *kFilterNoMatchLines[] = {
    "even the search bar is confused",
    "that track is hiding in another playlist",
    "typo energy detected",
    "the playlist pleads the fifth",
    "wrong title, wrong artist, or wrong timeline",
    "nothing here but vibes and a text cursor",
    "the bassline refuses to comment",
    "try fewer letters, more luck",
    "the tracks have gone feral",
    "the filter is full of confidence",
    "this is not the song you're looking for",
    "your query hit a brick wall with headphones",
    "zero tracks, maximum intrigue",
    "the playlist has no notes",
};
inline constexpr const char *kGuestLines[] = {
    "guest mode: mysterious, unsubscribed, slightly dangerous",
    "browsing incognito with main character energy",
    "no account, no history, no alibi",
    "guest privileges: search now, chaos later",
    "signed out and thriving (allegedly)",
    "temporary access, permanent questionable taste",
    "you're a guest here; act natural",
    "window shopping the entire internet",
};
inline constexpr const char *kIdlePlayerLines[] = {
    "the aux is warm, the queue is cold",
    "waiting for a banger to step forward",
    "this silence has terrible pacing",
    "press play and we'll pretend that was the plan",
    "the speaker is doing its best impression of a brick",
    "absolutely nothing playing; very avant-garde",
    "a blank track with infinite potential",
};
inline constexpr const char *kErrorFlavor[] = {
    "the signal left without saying goodbye",
    "the internet pretended not to see that",
    "the vibe check hit a pothole",
    "the backend is having a moment",
    "temporary turbulence, keep your headphones on",
};

// Studio / party flavouring
inline constexpr const char *kStudioLines[] = {
    "no projects yet, only raw potential",
    "the studio is quiet, the ideas are loud",
    "no scratchpad yet; the muse is lurking",
    "nothing matches, but the vibe is still in the room",
};
inline constexpr const char *kPartyLines[] = {
    "No party running. The aux cord is unattended.",
    "Party's over? The queue demands a recount.",
    "No guests yet. The QR code is doing stretches.",
    "Party mode is idle; the snacks are imaginary.",
};
} // namespace jokes
