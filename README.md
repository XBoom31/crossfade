<div align="center">

<img src="assets/crossfade.svg" alt="crossfade" width="84"/>

# crossfade

### YouTube Music, without the browser.

A native desktop YouTube Music client written in C++17 — SDL2 + OpenGL + Dear ImGui, with libmpv for playback.

[![Release](https://img.shields.io/github/v/release/XBoom31/crossfade?style=flat-square&color=c3148c)](https://github.com/XBoom31/crossfade/releases)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue?style=flat-square)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20Windows-blue?style=flat-square)](#install)
[![Build](https://img.shields.io/github/actions/workflow/status/XBoom31/crossfade/build.yml?style=flat-square&label=build)](https://github.com/XBoom31/crossfade/actions)

[**Download**](https://github.com/XBoom31/crossfade/releases) · [Highlights](#highlights) · [Screenshots](#screenshots) · [Install](#install) · [Docs](#documentation)

</div>

<a href="docs/screenshots/native-home.jpg"><img src="docs/screenshots/native-home.jpg" alt="crossfade Home" width="100%"/></a>

## Highlights

- **Fast native reading and playback.** Search, Home, albums, artists, radio, podcasts, lyrics and playlists go through a native C++ InnerTube/HTTP client. Python/yt-dlp is still shipped as a fallback for the pieces that need it, but it is not the hot path.
- **Real crossfade and AutoMix.** Two libmpv players blend tracks into each other. Plain crossfade uses the duration you choose; Smart AutoMix adds BPM/key/energy analysis, tempo-matched phrases, bass swap, smart trim fades and safe fallbacks when analysis is missing. Tracks not yet in the local cache skip the blend and start from the top when they become available.
- **Lyrics you can actually leave on screen.** Word- and syllable-timed lyrics from Unison/Better Lyrics, with line-timed fallbacks, automatic translation/romanization, click-to-seek, a docked panel and a full-screen immersive stage. Optional local ONNX Auto-Sync can align plain lyrics to a track; installers fetch the pinned aligner, vocabulary and beat models (~400 MB) into the config `models` folder (optional vocal/karaoke/diarization models can still be placed there manually).
- **Offline is the default.** Played tracks are cached as they stream. Downloads can be managed separately, with an optional cache size cap and least-played eviction. Local audio files can be imported from disk.
- **Measured loudness normalization.** Optional EBU R128 track normalization measures each track's integrated loudness and true peak with ffmpeg `ebur128`, caches the result, and applies a static gain to your target LUFS while respecting a true-peak ceiling. Gains that arrive mid-track ramp smoothly over about two seconds instead of jumping.
- **Your library.** Likes, saved albums and artists, playlists, history, play stats and local files live in one local SQLite library. YouTube account playlists can be pulled and mirrored back when you opt in. Playlists export to M3U/XSPF/MP3, and Spotify playlists can be imported.
- **Room correction that measures your room.** Sweep with your phone, save a correction per room/device, and apply it in the player's audio chain. The manual EQ, room EQ, bass/treble tone trim and echo effect all run through the same chain. (PC microphone capture is Linux-only; phone measurement works with the built-in sweep page.)
- **Party mode from phones.** Run a LAN party queue with a QR code: guests search, paste links and add songs; optional approval, limits and fair round-robin queueing. Optional Cloudflare tunnel for remote guests.
- **Studio.** Keep notes, sections, lyrics, beat analysis and timing ideas in one project next to your music — with undo, save/relink and waveform tools. See [docs/SONGWRITING-MODE.md](docs/SONGWRITING-MODE.md).
- **Native desktop details.** MPRIS on Linux; SMTC media keys, media flyout, tray icon and toasts on Windows; Discord Rich Presence with the built-in crossfade app (overridable with `P100_DISCORD_CLIENT_ID`); warm start with a system tray icon on Windows and an in-app quit button; low-power mode; dark/light themes and accent colours; configurable shortcuts.

## Screenshots

| Home with synced lyrics | Full-screen lyrics |
|:---:|:---:|
| <a href="docs/screenshots/native-home.jpg"><img src="docs/screenshots/native-home.jpg" width="100%"/></a> | <a href="docs/screenshots/native-lyrics.jpg"><img src="docs/screenshots/native-lyrics.jpg" width="100%"/></a> |

| Playlists | Settings |
|:---:|:---:|
| <a href="docs/screenshots/playlists.png"><img src="docs/screenshots/playlists.png" width="100%"/></a> | <a href="docs/screenshots/native-settings.jpg"><img src="docs/screenshots/native-settings.jpg" width="100%"/></a> |

| Party | Up Next |
|:---:|:---:|
| <a href="docs/screenshots/party.png"><img src="docs/screenshots/party.png" width="100%"/></a> | <a href="docs/screenshots/queue.png"><img src="docs/screenshots/queue.png" width="100%"/></a> |

## Install

### Windows (fresh PC, no dev tools)

1. Download **[`install-crossfade.cmd`](https://github.com/XBoom31/crossfade/releases/latest/download/install-crossfade.cmd)**.
2. Double-click it. It installs per-user under `%LOCALAPPDATA%\crossfade`, sets up a private Python runtime, and verifies the downloaded ZIP against the release's `SHA256SUMS`.
3. Launch **crossfade** from the Start Menu.
4. Sign in via **Settings → YouTube Music**, or the Start Menu **crossfade-login** helper.

The Windows build includes a bundled runtime (SDL2, libmpv, FFmpeg, optional ONNX Runtime/DirectML) and media controls through SMTC. You do not need admin rights. Low-power-on-battery, room EQ and the other platform-specific notes are honest about what works where.

> Closing the window hides crossfade to the Windows system tray and keeps a warm background instance running by default. Click the tray icon to reopen it, right-click it to play/pause, skip or quit, or turn off Warm start in **Settings → System → Warm start**.

### Linux

Download an AppImage, tarball, `.deb` or `.rpm` from **[Releases](https://github.com/XBoom31/crossfade/releases)**.

Or install from a checkout:

```bash
./install.sh
```

`install.sh` builds with CMake, installs to `~/.local` by default, creates the Python backend venv and fetches the Deno runtime yt-dlp needs for YouTube's challenge checks. Resulting executables:

```text
~/.local/bin/crossfade
~/.local/bin/crossfade-align
~/.local/bin/crossfade-login
~/.local/share/crossfade/
```

Build dependencies: `cmake`, `g++`, `pkg-config`, `SDL2`, `mpv`/libmpv, `glib2`, `libnotify`, `OpenSSL` (optional native HTTP), `ffmpeg` (loudness analysis, Auto-Sync and playlist export), Python 3, `curl`.

### Signing in

crossfade can browse, search, play public music and use local library features in guest mode. For Home recommendations, your YouTube playlists and write-back, sign in once (browser cookies or paste request headers). Run `crossfade-login` or use **Settings → YouTube Music**.

## Keyboard shortcuts

Global defaults (all rebindable in **Settings → Shortcuts**):

| Action | Keys |
|---|---|
| Play / pause | `Space` |
| Next / previous track | `Ctrl+Right` / `Ctrl+Left` |
| Seek ±5 s / ±20 s | `Left` / `Right`, `Shift+Left` / `Shift+Right` |
| Volume ±5% / ±10% | `Up` / `Down`, `Shift+Up` / `Shift+Down` |
| Focus search | `/` or `Ctrl+F` |
| Back / clear search | `Esc` |
| Toggle sidebar | `S` |
| Open Up Next queue | `Q` |
| Toggle lyrics panel | `L` |
| Full-screen lyrics | `Return` or `Shift+L` |
| Toggle music video / theater | `V` / `F` |
| Scroll page to top | `T` |
| Toggle low power | `Shift+P` |
| Open Party mode | `P` |
| Open Settings | `Ctrl+,` |
| Shortcut help | `Shift+/` |

Optional **Vim navigation** adds a focused-row cursor with `J`/`K` movement and row actions such as `E` (queue), `Shift+F` (like), `R` (radio), `A` (add to playlist) and `M` (menu).

## Documentation

- [Architecture](docs/ARCHITECTURE.md) — modules, data flow, threading
- [Party mode](docs/PARTY-MODE.md) — phone queue, limits, tunnel, privacy
- [Room correction](docs/ROOM-CORRECTION.md) — phone sweep, rooms and EQ chain
- [Songwriting mode](docs/SONGWRITING-MODE.md) — Studio projects, sections, waveforms
- [Known issues](docs/KNOWN-ISSUES.md) — verified deferred limitations
- [Third-party notices](THIRD-PARTY-NOTICES.md) — licenses and attribution
- [Changelog](CHANGELOG.md)

## Build from source

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/crossfade
```

Optional: `scripts/fetch-onnxruntime.sh` (Linux) or `scripts/fetch-onnxruntime.ps1` (Windows) provisions ONNX Runtime for local Auto-Sync; `scripts/fetch-autosync-models.py` fetches the pinned Auto-Sync models into the config models folder (installers run it automatically, and on Linux crossfade also runs it in the background when required models are missing after an update; set `P100_SKIP_AUTOSYNC_MODELS=1` to skip); `scripts/fetch-js-runtime.sh` fetches the pinned Deno runtime. Offline Python wheels can be placed in `wheels/` for `./install.sh`. For a custom Discord Rich Presence application, pass `-DCROSSFADE_DISCORD_CLIENT_ID=<application-id>` (the built-in crossfade app id is used by default; `P100_DISCORD_CLIENT_ID` still overrides at runtime).

## Data and privacy

- No telemetry. Settings, library, caches and session live under `%APPDATA%\crossfade` (Windows) or `~/.config/crossfade` (Linux); override with `P100_CONFIG_DIR`.
- Sign-in cookies live in `browser.json` in that config folder. They are never logged.
- **Settings → System → Data transfer** exports/imports selected sections as one portable ZIP, with a safety copy of replaced data on import.
- The library gets a rolling daily backup (`library-backup-auto.db`); unreadable databases are preserved as `library.db.corrupt-*` before a fresh library is created.
- Loudness measurements are cached per track in `<config>/loudness/` and invalidated when the cached audio file changes.
- Lyrics come from Unison/Better Lyrics, LRCLIB, lyrics.ovh and YouTube Music/LyricFind through the native or Python backend; lyrics remain the property of their respective providers.
- See [SECURITY.md](SECURITY.md) for local credential storage and update-verification details.

## License

[GPL-3.0](LICENSE). Third-party components and attribution are listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
