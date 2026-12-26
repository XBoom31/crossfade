#pragma once

#include "imgui.h"

// Full-screen immersive background composite (plain OpenGL 3 core; WGL and
// GLX). Replaces the coarse wash-grid quads, blurred cover image, scrim and
// edge vignette with one opaque pass in the exact same layer order.

struct ImmersiveBgParams
{
    float disp_w = 0.0f, disp_h = 0.0f; // ImGui display size in logical px
    float origin_x = 0.0f, origin_y = 0.0f;
    float view_w = 0.0f, view_h = 0.0f;
    int grid_cols = 14, grid_rows = 9;
    const ImVec4 *grid = nullptr; // (cols+1)*(rows+1), row-major [r*(cols+1)+c]
    bool grid_upload = false;
    bool *grid_dirty = nullptr; // cleared once the texture upload really runs

    unsigned int cover_tex = 0;
    float cover_uv0x = 0.0f, cover_uv0y = 0.0f;
    float cover_uv1x = 1.0f, cover_uv1y = 1.0f;
    float cover_alpha = 0.0f;

    ImVec4 scrim_color{0.0f, 0.0f, 0.0f, 1.0f};
    float scrim_alpha = 0.0f;

    ImVec4 vignette_color{0.0f, 0.0f, 0.0f, 1.0f};
    float vignette_alpha = 0.0f;
    float vignette_w = 0.0f, vignette_h = 0.0f;
};

namespace immersive_bg
{

bool available();
void draw_callback(const ImDrawList *parent_list, const ImDrawCmd *cmd);

} // namespace immersive_bg
