#include "ui_region_cache.h"

#include <GL/gl.h>

#include <algorithm>
#include <cstdint>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_TEXTURE_BINDING_2D
#define GL_TEXTURE_BINDING_2D 0x8069
#endif
#ifndef GL_SCISSOR_BOX
#define GL_SCISSOR_BOX 0x0C10
#endif
#ifndef GL_TEXTURE_2D
#define GL_TEXTURE_2D 0x0DE1
#endif

bool UiRegionCache::ensure_texture(int w, int h)
{
    if (w <= 0 || h <= 0)
        return false;
    if (tex && tex_w == w && tex_h == h)
        return true;
    if (tex)
    {
        glDeleteTextures(1, &tex);
        tex = 0;
    }
    tex_w = 0;
    tex_h = 0;
    GLint prev_tex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    if (tex)
    {
        tex_w = w;
        tex_h = h;
        valid = false;
        return true;
    }
    return false;
}

void UiRegionCache::queue_capture(int x0, int y_top, int x1, int y_bottom,
                                  int framebuffer_w, int framebuffer_h,
                                  float sx, float sy,
                                  ImVec2 screen_min, ImVec2 screen_max)
{
    const int cw = x1 - x0;
    const int ch = y_bottom - y_top;
    if (cw < 4 || ch < 4 || !ensure_texture(cw, ch))
        return;
    fb_w = framebuffer_w;
    fb_h = framebuffer_h;
    scale_x = sx;
    scale_y = sy;
    draw_min = screen_min;
    draw_max = screen_max;
    cap_x = x0;
    cap_y = framebuffer_h - y_bottom;
    cap_w = cw;
    cap_h = ch;
    valid = false;
    capture_pending = true;
}

void ui_region_cache_capture_cb(const ImDrawList *, const ImDrawCmd *cmd)
{
    UiRegionCache *cache = cmd ? (UiRegionCache *)cmd->UserCallbackData : nullptr;
    if (!cache || !cache->capture_pending || !cache->tex)
        return;
    GLint prev_tex = 0, prev_box[4] = {0, 0, 0, 0};
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_SCISSOR_BOX, prev_box);
    if (scissor)
        glDisable(GL_SCISSOR_TEST);
    glBindTexture(GL_TEXTURE_2D, cache->tex);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cache->cap_x, cache->cap_y,
                        cache->cap_w, cache->cap_h);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    if (scissor)
    {
        glEnable(GL_SCISSOR_TEST);
        glScissor(prev_box[0], prev_box[1], prev_box[2], prev_box[3]);
    }
    cache->capture_pending = false;
    cache->valid = true;
    ++cache->version;
}
