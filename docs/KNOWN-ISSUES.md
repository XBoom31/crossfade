# Known issues

Reviewed findings that are intentionally **not** fixed yet. Each entry records
what is wrong, why it was deferred, and where to start.

---

## Deferred

### Cover cache is keyed only by scope string
**Ref:** F-0027 — `src/ui/ui_components.cpp:538`

`s_scope_cover` maps `scope -> last URL`. List call sites share one scope
(`"radio"` for every seed tile, `"party"` for two different tiles,
`"search_suggest"` for all suggestions, `"spotify_library"` for all entries),
so the "never downgrade" fallback can paint another item's cover while a new
texture loads.

**Why deferred:** requires a per-slot identity from every call site. Keys that
are too unique disable the fallback (placeholder flashes); keys that collide
keep the wrong art.

**Start:** extend `ui_draw_cover()` with a slot id (track / entry / suggestion
id), key `s_scope_cover` by that id, and keep `scope` for animation identity.

### Radio seed memoization can serve stale seeds
**Ref:** F-0030 — `src/ui/ui_radio.cpp:255`

The memo signature mixes list sizes, the newest play-log timestamp, the
recommendations size and `stats_dirty`. Equal-size content swaps (like one
track and like another; refresh recommendations with the same count; replace a
download) do not invalidate it, so seed ordering/art can be stale.

**Why deferred:** tightening the signature risks recomputing the full seed walk
(which scans history, liked, downloads, stats and recommendations) every frame.

**Start:** add an atomic `library_generation` to `AppState`, bump it at every
library mutation, and mix it into the signature.

### ZIP import extraction bytes are not capped (accepted limitation)
**Ref:** F-0024 — `py/cf_backend/transfer.py`

`manifest.json` and the entry count are bounded. Total extracted bytes are
intentionally not capped: a legitimate backup that includes the audio cache is
multi-GB. A crafted archive can still fill the disk.

**If stricter protection is wanted:** add a free-disk preflight and per-entry
uncompressed-size sanity checks, not a total-size cap.

---

## Product limitations (honest labels)

- **No sample-accurate gapless playback.** Consecutive same-album tracks and
  exclusive-output hand-offs load the next file without overlap or trimming,
  but the hand-off is not sample-accurate. The UI says so.
- **Loudness normalization is track-based and needs ffmpeg.** The toggle
  measures integrated loudness and true peak with ffmpeg `ebur128`, caches it
  under `<config>/loudness/`, and applies a static gain limited by the target
  LUFS/true-peak ceiling (no album gain and no ReplayGain tag parsing). A
  first-time uncached stream is analyzed in the background, so its gain ramps
  in smoothly over about two seconds once that analysis finishes; long remote
  streams are measured after they land in the cache. The setting's legacy JSON
  key remains `volume_normalization`.
- **Some Auto-Sync models still require manual placement.** Installers automatically fetch the pinned MMS/wav2vec2 CTC aligner, vocab and Beat This model (~400 MB) into the models folder (or the shared install folder for deb/rpm); set `P100_SKIP_AUTOSYNC_MODELS=1` to skip. Optional vocal-separation, karaoke and diarization models are not downloaded and must be placed in the config `models` folder; the app reports what is missing.
  bundled/linked, but MMS/wav2vec2, vocal-separation and beat models must be
  placed in the config `models` folder; the app reports what is missing.
- **Some platform settings are platform-specific.** PC microphone capture for
  room correction and automatic room switching follow the Linux capture/device
  path; the Windows UI hides the device-switch checkbox and explains the
  limitation. Audio output device selection/hotplug is not exposed in-app; mpv
  uses the system default output.
- **Lyrics offset is global.** The ±5 s timing offset applies to all tracks;
  there is no per-track lyric offset override.
- **M3U/XSPF import and drag-and-drop are not implemented.** Local audio files
  can be added from Studio's picker (on Linux/Windows path field as available)
  and played/searched; playlist import currently covers Spotify links, not
  arbitrary M3U/XSPF files dropped onto the window.
- **Code organisation debt.** A few large modules (`ui_lyrics_immersive.cpp`,
  `ytdlp.cpp`, `ui_settings.cpp`, `browse.cpp`, `app.cpp`) still mix concerns.
  Splitting them is a refactor with high regression risk and is tracked here
  rather than mixed into the correctness hardening branch.

---

## Reviewed, no action

- **F-0017** (`_warm_client` in `py/cf_backend/core.py`) — CPython's GIL makes
  the assignment atomic. Threads can briefly prefer different player clients;
  there is no memory-unsafe race.
- **F-0018** (`_stream_disk_loaded` set before loading) — it is an "attempt
  once" flag; a failed initial load is recovered per-id by
  `_stream_disk_lookup()` on every in-memory cache miss.
- **F-0020** (`album_for_track` broad `except` in `py/cf_backend/core.py`) —
  the lookup is best-effort metadata enrichment; failure intentionally falls
  through to the title+artist search. Narrowing the catch would only change
  which failures reach the fallback, not the outcome.
- **F-0021** (`_stream_disk_lookup` swallowing read/parse errors) — the shared
  on-disk URL cache is explicitly best-effort; a broken/absent file must not
  fail a resolve, and the caller already falls back to fresh extraction.
- **F-0022** (`_ydl_cls`/`_ydl_tried` import race) — under the GIL the worst
  case is a thread seeing `_ytdl_tried` set while `_ydl_cls` is still `None`,
  which falls back to the yt-dlp subprocess for that resolve. No partial
  object or memory-unsafe access; only reachable with
  `P100_WARM_EXTRACTOR=1`.
- **F-0004** — duplicate of F-0005 (manual crossfade promotion forcing play);
  fixed with the `cda5e89` batch.

---

## Fixed (for reference)

`cda5e89` (pushed): playlist write-back parser (`F-0032`), artist-detail mutex
(`F-0008`), album worker locking (`F-0009`), MPRIS PlayPause state (`F-0001`),
session-restore track identity (`F-0002`), crossfade pause promotion (`F-0005`),
local radio seeds (`F-0029`), backend UTF-8 stdio (`F-0031`), yt-dlp timeout
(`F-0016`), ZIP backslash traversal (`F-0023`).

Earlier follow-up: podcast/Youtube worker locking (`F-0010`, `F-0011`),
home/search/Studio error-state locks (`F-0012`, `F-0013`, `F-0015`),
`backend_status` accessors and the deferred `status_text` flag (`F-0014`),
in-memory stream-cache pruning (`F-0019`), ZIP manifest/entry bounds
(`F-0024`, partial), Windows oversized-reply cap (`F-0033`) and partial-write
handling (`F-0035`), endless-radio retry (`F-0006`), manual-fade Cancel cleanup
(`F-0007`), symlink-free export trees (`F-0025`), fresh context-menu playlist
field (`F-0028`), tolerant playlist count parsing (`F-0036`), export spawn
guard (`F-0026`, partial).

Audit hardening pass (`fix/audit-hardening`):

- MPRIS/SMTC commands now resolve the audible player through `display_player()`
  (`F-0003`), including stop/seek/position during a crossfade.
- `json_find_object()` is quote-aware and stack-based with brace-in-string
  regressions (`F-0034`), feeding track/playlist parsing.
- `tasks::spawn()` catches exceptions, logs them, and marks the task failed in
  diagnostics instead of terminating the process.
- Zero-volume crossfade fallbacks no longer blast audio; AutoMix detects
  podcasts by track/source instead of the current tab.
- Settings writes are atomic with a `.bak` recovery copy; safe mode is one-shot
  and does not overwrite the user's real preferences.
- SQLite corruption is preserved (`library.db.corrupt-*` plus WAL) and a fresh
  library starts with a user-visible notice; transaction failures surface as
  toasts; rolling daily auto-backup added.
- Lyrics outage/rate-limit responses are no longer cached as "no lyrics";
  explicit Retry/Refetch bypasses cache.
- Windows battery detection, Unicode/UTF-8 manifest + long-path manifest,
  broad `CreateProcessW` launches, correct argv quoting, owner-only cookie
  exports (`0600` from creation), config directory `0700` on Unix, and
  diagnostics path redaction.
- Replaced single-pass dynamic `loudnorm` with measured EBU R128 track
  normalization (ffmpeg `ebur128` integrated LUFS + true peak, cached per-track
  measurements, static gain with true-peak and boost/cut limits, target and
  ceiling controls). Exclusive/gapless claims made honest; Windows room-EQ
  auto-switch checkbox hidden; installer SHA-256 verification, silent update
  flag, uninstaller and GPL notices packaging.
