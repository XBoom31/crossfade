# Vendored challenge solver

lib.min.js and core.min.js are the JavaScript challenge solver from
[yt-dlp-ejs](https://github.com/yt-dlp/ejs) **0.9.0**, vendored so the native
resolver can solve YouTube's sig/
 player challenges with Deno without
starting Python or yt-dlp.

- Upstream: https://github.com/yt-dlp/ejs
- License: Unlicense AND MIT AND ISC (see LICENSE)
- Update together with the yt-dlp[default] pin in equirements.txt; YouTube
  rotates its player JS and older solver versions stop working.

The app invokes these files from src/net/ytdlp.cpp (solve_challenges):
lib.min.js provides the runtime helpers, core.min.js exports jsc.default.
