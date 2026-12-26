#pragma once

#include "imgui.h"

#include <cstdint>

// Small reusable GPU region snapshot used by the static interface caches.
// A region is drawn live once, copied into an RGBA8 texture from the current
// framebuffer, and later replayed as a single opaque image while its signature
// is unchanged. Plain OpenGL 1.1 copy path; WGL and GLX.

struct UiRegionCache
{
    unsigned int tex = 0;
    int tex_w = 0;
    int tex_h = 0;

    int fb_w = 0;
    int fb_h = 0;
    float scale_x = 1.0f;
    float scale_y = 1.0f;

    ImVec2 draw_min;
    ImVec2 draw_max;

    bool valid = false;
    bool capture_pending = false;
    int cap_x = 0;
    int cap_y = 0;
    int cap_w = 0;
    int cap_h = 0;
    uint64_t version = 0;

    bool ensure_texture(int w, int h);
    void queue_capture(int x0, int y_top, int x1, int y_bottom,
                       int framebuffer_w, int framebuffer_h,
                       float sx, float sy,
                       ImVec2 screen_min, ImVec2 screen_max);
};

void ui_region_cache_capture_cb(const ImDrawList *parent_list, const ImDrawCmd *cmd);
