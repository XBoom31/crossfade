#pragma once

// Half-resolution batched soft-glow layer for the immersive lyrics background
// (plain OpenGL 3 core; WGL and GLX). A radial falloff texture stands in for
// the exact soft_glow() profile; glows are accumulated source-over into one
// premultiplied RGBA8 target and composited with a single bilinear quad.

#include "imgui.h"

struct ImmersiveGlowItem
{
    ImVec2 centre;
    float radius = 0.0f;
    ImVec4 color;
    float peak = 0.0f;
};

struct ImmersiveGlowBatch
{
    int count = 0;
    ImmersiveGlowItem items[16];
};

namespace immersive_glow
{

bool available();
void add(ImmersiveGlowBatch &batch, ImVec2 centre, float radius, const ImVec4 &color,
         float peak);
void draw_callback(const ImDrawList *parent_list, const ImDrawCmd *cmd);

} // namespace immersive_glow
