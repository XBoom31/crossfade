#pragma once

#include "imgui.h"

#include <cstdint>

// Static shell compositor for the normal view. Cached opaque interface regions
// (sidebar, header, Home list, ...) and the cached ambient backdrop are baked
// into one full-window texture; steady frames then present that texture in a
// single blit instead of replaying every cached region over the backdrop.
// Plain OpenGL 3 core (WGL and GLX).

void ui_shell_begin_frame();

// Either register the cached region for shell compositing, or draw it through
// ImGui when the shell cache is disabled/unavailable.
void ui_shell_add_or_draw(ImDrawList *dl, unsigned int tex, ImVec2 draw_min,
                          ImVec2 draw_max, uint64_t version);

// Composite backdrop + registered regions into the shell cache and blit it to
// the current framebuffer. Returns false when there is nothing ready to blit.
bool ui_shell_blit();

// Fallback after the backdrop was rendered directly: paint registered regions
// over it in order.
void ui_shell_draw_layers_over();
