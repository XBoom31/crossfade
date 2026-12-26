#pragma once

// Backwards-compatible view into the central joke bank.
#include "jokes.h"

namespace playlist_subtitles
{
inline constexpr auto &kLines = jokes::kPlaylistSubtitles;
inline constexpr std::size_t kCount = jokes::kPlaylistSubtitleCount;
} // namespace playlist_subtitles
