#include "ui_shell_cache.h"

#include "ui_backdrop.h"

#include <SDL2/SDL.h>
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef GL_VERTEX_SHADER
#define GL_VERTEX_SHADER 0x8B31
#endif
#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER 0x8B30
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS 0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS 0x8B82
#endif
#ifndef GLchar
typedef char GLchar;
#endif
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_READ_BUFFER
#define GL_READ_BUFFER 0x0C02
#endif
#ifndef GL_DRAW_BUFFER
#define GL_DRAW_BUFFER 0x0C01
#endif
#ifndef GL_BACK
#define GL_BACK 0x0405
#endif
#ifndef GL_ACTIVE_TEXTURE
#define GL_ACTIVE_TEXTURE 0x84E0
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_TEXTURE_BINDING_2D
#define GL_TEXTURE_BINDING_2D 0x8069
#endif
#ifndef GL_CURRENT_PROGRAM
#define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_BLEND_SRC_RGB
#define GL_BLEND_SRC_RGB 0x80C9
#endif
#ifndef GL_BLEND_DST_RGB
#define GL_BLEND_DST_RGB 0x80C8
#endif
#ifndef GL_BLEND_SRC_ALPHA
#define GL_BLEND_SRC_ALPHA 0x80CB
#endif
#ifndef GL_BLEND_DST_ALPHA
#define GL_BLEND_DST_ALPHA 0x80CA
#endif
#ifndef GL_SCISSOR_BOX
#define GL_SCISSOR_BOX 0x0C10
#endif
#ifndef GL_VIEWPORT
#define GL_VIEWPORT 0x0BA2
#endif
#ifndef GL_TEXTURE_MIN_FILTER
#define GL_TEXTURE_MIN_FILTER 0x2801
#endif
#ifndef GL_TEXTURE_MAG_FILTER
#define GL_TEXTURE_MAG_FILTER 0x2800
#endif
#ifndef GL_TEXTURE_WRAP_S
#define GL_TEXTURE_WRAP_S 0x2802
#endif
#ifndef GL_TEXTURE_WRAP_T
#define GL_TEXTURE_WRAP_T 0x2803
#endif
#ifndef GL_TEXTURE_2D
#define GL_TEXTURE_2D 0x0DE1
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

typedef GLuint(APIENTRY *PFN_scCreateShader)(GLenum);
typedef void(APIENTRY *PFN_scShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
typedef void(APIENTRY *PFN_scCompileShader)(GLuint);
typedef void(APIENTRY *PFN_scGetShaderiv)(GLuint, GLenum, GLint *);
typedef void(APIENTRY *PFN_scGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void(APIENTRY *PFN_scDeleteShader)(GLuint);
typedef GLuint(APIENTRY *PFN_scCreateProgram)(void);
typedef void(APIENTRY *PFN_scAttachShader)(GLuint, GLuint);
typedef void(APIENTRY *PFN_scLinkProgram)(GLuint);
typedef void(APIENTRY *PFN_scGetProgramiv)(GLuint, GLenum, GLint *);
typedef void(APIENTRY *PFN_scGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void(APIENTRY *PFN_scDeleteProgram)(GLuint);
typedef void(APIENTRY *PFN_scUseProgram)(GLuint);
typedef GLint(APIENTRY *PFN_scGetUniformLocation)(GLuint, const GLchar *);
typedef void(APIENTRY *PFN_scUniform1i)(GLint, GLint);
typedef void(APIENTRY *PFN_scUniform2f)(GLint, GLfloat, GLfloat);
typedef void(APIENTRY *PFN_scUniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void(APIENTRY *PFN_scGenVertexArrays)(GLsizei, GLuint *);
typedef void(APIENTRY *PFN_scBindVertexArray)(GLuint);
typedef void(APIENTRY *PFN_scDrawArrays)(GLenum, GLint, GLsizei);
typedef void(APIENTRY *PFN_scActiveTexture)(GLenum);
typedef void(APIENTRY *PFN_scGenFramebuffers)(GLsizei, GLuint *);
typedef void(APIENTRY *PFN_scBindFramebuffer)(GLenum, GLuint);
typedef void(APIENTRY *PFN_scFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum(APIENTRY *PFN_scCheckFramebufferStatus)(GLenum);
typedef void(APIENTRY *PFN_scDeleteFramebuffers)(GLsizei, const GLuint *);
typedef void(APIENTRY *PFN_scBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint,
                                              GLbitfield, GLenum);

namespace
{

PFN_scCreateShader gl_CreateShader = nullptr;
PFN_scShaderSource gl_ShaderSource = nullptr;
PFN_scCompileShader gl_CompileShader = nullptr;
PFN_scGetShaderiv gl_GetShaderiv = nullptr;
PFN_scGetShaderInfoLog gl_GetShaderInfoLog = nullptr;
PFN_scDeleteShader gl_DeleteShader = nullptr;
PFN_scCreateProgram gl_CreateProgram = nullptr;
PFN_scAttachShader gl_AttachShader = nullptr;
PFN_scLinkProgram gl_LinkProgram = nullptr;
PFN_scGetProgramiv gl_GetProgramiv = nullptr;
PFN_scGetProgramInfoLog gl_GetProgramInfoLog = nullptr;
PFN_scDeleteProgram gl_DeleteProgram = nullptr;
PFN_scUseProgram gl_UseProgram = nullptr;
PFN_scGetUniformLocation gl_GetUniformLocation = nullptr;
PFN_scUniform1i gl_Uniform1i = nullptr;
PFN_scUniform2f gl_Uniform2f = nullptr;
PFN_scUniform4f gl_Uniform4f = nullptr;
PFN_scGenVertexArrays gl_GenVertexArrays = nullptr;
PFN_scBindVertexArray gl_BindVertexArray = nullptr;
PFN_scDrawArrays gl_DrawArrays = nullptr;
PFN_scActiveTexture gl_ActiveTexture = nullptr;
PFN_scGenFramebuffers gl_GenFramebuffers = nullptr;
PFN_scBindFramebuffer gl_BindFramebuffer = nullptr;
PFN_scFramebufferTexture2D gl_FramebufferTexture2D = nullptr;
PFN_scCheckFramebufferStatus gl_CheckFramebufferStatus = nullptr;
PFN_scDeleteFramebuffers gl_DeleteFramebuffers = nullptr;
PFN_scBlitFramebuffer gl_BlitFramebuffer = nullptr;

GLuint g_prog = 0, g_vao = 0;
GLint u_disp = -1, u_rect = -1, u_tex = -1;
int g_init_state = 0;

GLuint g_fbo = 0, g_tex = 0;
int g_w = 0, g_h = 0;
uint64_t g_fingerprint = 0;
bool g_fbo_valid = false;

struct ShellLayer
{
    unsigned int tex = 0;
    ImVec2 min, max;
    uint64_t version = 0;
};
ShellLayer g_layers[8];
int g_layer_count = 0;

bool enabled()
{
    static const bool env = []() {
        const char *v = std::getenv("P100_SHELL_CACHE");
        return !(v && v[0] == '0' && v[1] == '\0');
    }();
    return env;
}

template <typename T>
bool load_fn(T &fn, const char *name)
{
    fn = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
    return fn != nullptr;
}

GLuint compile_shader(GLenum type, const char *src)
{
    GLuint sh = gl_CreateShader(type);
    gl_ShaderSource(sh, 1, &src, nullptr);
    gl_CompileShader(sh);
    GLint ok = GL_FALSE;
    gl_GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {0};
        gl_GetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "Shell cache shader compile failed: %s\n", log);
        gl_DeleteShader(sh);
        return 0;
    }
    return sh;
}

bool ensure_shader()
{
    if (g_init_state != 0)
        return g_init_state > 0;
    const bool loaded =
        load_fn(gl_CreateShader, "glCreateShader") &&
        load_fn(gl_ShaderSource, "glShaderSource") &&
        load_fn(gl_CompileShader, "glCompileShader") &&
        load_fn(gl_GetShaderiv, "glGetShaderiv") &&
        load_fn(gl_GetShaderInfoLog, "glGetShaderInfoLog") &&
        load_fn(gl_DeleteShader, "glDeleteShader") &&
        load_fn(gl_CreateProgram, "glCreateProgram") &&
        load_fn(gl_AttachShader, "glAttachShader") &&
        load_fn(gl_LinkProgram, "glLinkProgram") &&
        load_fn(gl_GetProgramiv, "glGetProgramiv") &&
        load_fn(gl_GetProgramInfoLog, "glGetProgramInfoLog") &&
        load_fn(gl_DeleteProgram, "glDeleteProgram") &&
        load_fn(gl_UseProgram, "glUseProgram") &&
        load_fn(gl_GetUniformLocation, "glGetUniformLocation") &&
        load_fn(gl_Uniform1i, "glUniform1i") &&
        load_fn(gl_Uniform2f, "glUniform2f") &&
        load_fn(gl_Uniform4f, "glUniform4f") &&
        load_fn(gl_GenVertexArrays, "glGenVertexArrays") &&
        load_fn(gl_BindVertexArray, "glBindVertexArray") &&
        load_fn(gl_DrawArrays, "glDrawArrays") &&
        load_fn(gl_ActiveTexture, "glActiveTexture") &&
        load_fn(gl_GenFramebuffers, "glGenFramebuffers") &&
        load_fn(gl_BindFramebuffer, "glBindFramebuffer") &&
        load_fn(gl_FramebufferTexture2D, "glFramebufferTexture2D") &&
        load_fn(gl_CheckFramebufferStatus, "glCheckFramebufferStatus") &&
        load_fn(gl_DeleteFramebuffers, "glDeleteFramebuffers") &&
        load_fn(gl_BlitFramebuffer, "glBlitFramebuffer");
    if (!loaded)
    {
        g_init_state = -1;
        return false;
    }
    static const char *kVert = R"GLSL(#version 130
uniform vec2 u_disp;
uniform vec4 u_rect;
out vec2 v_uv;
void main()
{
    vec2 q = vec2((gl_VertexID & 1) == 0 ? 0.0 : 1.0,
                  (gl_VertexID & 2) == 0 ? 0.0 : 1.0);
    vec2 p = mix(u_rect.xy, u_rect.zw, q);
    gl_Position = vec4(p.x / u_disp.x * 2.0 - 1.0,
                       1.0 - p.y / u_disp.y * 2.0, 0.0, 1.0);
    v_uv = vec2(q.x, 1.0 - q.y);
}
)GLSL";
    static const char *kFrag = R"GLSL(#version 130
in vec2 v_uv;
out vec4 frag_color;
uniform sampler2D u_tex;
void main()
{
    frag_color = texture(u_tex, v_uv);
}
)GLSL";
    const GLuint vs = compile_shader(GL_VERTEX_SHADER, kVert);
    const GLuint fs = compile_shader(GL_FRAGMENT_SHADER, kFrag);
    if (!vs || !fs)
    {
        if (vs)
            gl_DeleteShader(vs);
        if (fs)
            gl_DeleteShader(fs);
        g_init_state = -1;
        return false;
    }
    g_prog = gl_CreateProgram();
    gl_AttachShader(g_prog, vs);
    gl_AttachShader(g_prog, fs);
    gl_LinkProgram(g_prog);
    gl_DeleteShader(vs);
    gl_DeleteShader(fs);
    GLint ok = GL_FALSE;
    gl_GetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {0};
        gl_GetProgramInfoLog(g_prog, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "Shell cache shader link failed: %s\n", log);
        gl_DeleteProgram(g_prog);
        g_prog = 0;
        g_init_state = -1;
        return false;
    }
    u_disp = gl_GetUniformLocation(g_prog, "u_disp");
    u_rect = gl_GetUniformLocation(g_prog, "u_rect");
    u_tex = gl_GetUniformLocation(g_prog, "u_tex");
    gl_GenVertexArrays(1, &g_vao);
    g_init_state = 1;
    return true;
}

bool ensure_fbo(int w, int h)
{
    if (g_fbo && g_tex && g_w == w && g_h == h)
        return true;
    if (g_fbo)
        gl_DeleteFramebuffers(1, &g_fbo);
    if (g_tex)
        glDeleteTextures(1, &g_tex);
    g_fbo = 0;
    g_tex = 0;
    g_w = 0;
    g_h = 0;
    g_fbo_valid = false;
    GLint prev_fbo = 0, prev_tex = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGenTextures(1, &g_tex);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl_GenFramebuffers(1, &g_fbo);
    gl_BindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    gl_FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_tex, 0);
    const GLenum status = gl_CheckFramebufferStatus(GL_FRAMEBUFFER);
    gl_BindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        gl_DeleteFramebuffers(1, &g_fbo);
        glDeleteTextures(1, &g_tex);
        g_fbo = 0;
        g_tex = 0;
        return false;
    }
    g_w = w;
    g_h = h;
    g_fbo_valid = false;
    return true;
}

uint64_t mix_hash(uint64_t h, uint64_t v)
{
    v *= 0x9e3779b97f4a7c15ULL;
    v ^= v >> 29;
    v *= 0xbf58476d1ce4e5b9ULL;
    v ^= v >> 32;
    h ^= v;
    h *= 0x94d049bb133111ebULL;
    return h ^ (h >> 31);
}

uint64_t float_bits(float f)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return (uint64_t)bits;
}

uint64_t compute_fingerprint(int fbw, int fbh, unsigned int backdrop_tex,
                             uint64_t backdrop_version)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    h = mix_hash(h, (uint64_t)fbw);
    h = mix_hash(h, (uint64_t)fbh);
    h = mix_hash(h, (uint64_t)backdrop_tex);
    h = mix_hash(h, backdrop_version);
    h = mix_hash(h, (uint64_t)g_layer_count);
    for (int i = 0; i < g_layer_count; ++i)
    {
        const ShellLayer &l = g_layers[i];
        h = mix_hash(h, (uint64_t)l.tex);
        h = mix_hash(h, l.version);
        h = mix_hash(h, float_bits(l.min.x));
        h = mix_hash(h, float_bits(l.min.y));
        h = mix_hash(h, float_bits(l.max.x));
        h = mix_hash(h, float_bits(l.max.y));
    }
    return h;
}

void draw_quad(unsigned int tex, ImVec2 min, ImVec2 max)
{
    glBindTexture(GL_TEXTURE_2D, (GLuint)tex);
    gl_Uniform4f(u_rect, min.x, min.y, max.x, max.y);
    gl_DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

} // namespace

void ui_shell_begin_frame()
{
    g_layer_count = 0;
}

void ui_shell_add_or_draw(ImDrawList *dl, unsigned int tex, ImVec2 draw_min,
                          ImVec2 draw_max, uint64_t version)
{
    if (!enabled() || !tex || g_layer_count >= 8)
    {
        if (dl && tex)
            dl->AddImage((ImTextureID)(intptr_t)tex, draw_min, draw_max,
                         ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f), IM_COL32_WHITE);
        return;
    }
    ShellLayer &l = g_layers[g_layer_count++];
    l.tex = tex;
    l.min = draw_min;
    l.max = draw_max;
    l.version = version;
}

bool ui_shell_blit()
{
    if (!enabled() || g_layer_count <= 0 || !ensure_shader())
        return false;
    unsigned int backdrop_tex = 0, backdrop_fbo = 0;
    int bw = 0, bh = 0;
    uint64_t backdrop_version = 0;
    if (!ui_backdrop_cached_texture(backdrop_tex, bw, bh, backdrop_version,
                                    &backdrop_fbo))
        return false;
    ImGuiIO &io = ImGui::GetIO();
    const float sx = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
    const float sy = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
    const int fbw = std::max(1, (int)(io.DisplaySize.x * sx));
    const int fbh = std::max(1, (int)(io.DisplaySize.y * sy));
    if (fbw < 4 || fbh < 4 || !ensure_fbo(fbw, fbh))
        return false;

    GLint prev_fbo = 0, prev_read = 0, prev_draw = 0, prev_prog = 0, prev_vao = 0;
    GLint prev_active = GL_TEXTURE0, prev_tex = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0}, prev_scissor[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_READ_BUFFER, &prev_read);
    glGetIntegerv(GL_DRAW_BUFFER, &prev_draw);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    gl_ActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_SCISSOR_BOX, prev_scissor);
    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_scissor_en = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean prev_depth_en = glIsEnabled(GL_DEPTH_TEST);

    gl_BindVertexArray(g_vao);
    gl_UseProgram(g_prog);
    gl_Uniform1i(u_tex, 0);
    gl_Uniform2f(u_disp, io.DisplaySize.x, io.DisplaySize.y);

    const uint64_t fp = compute_fingerprint(fbw, fbh, backdrop_tex, backdrop_version);
    if (!g_fbo_valid || fp != g_fingerprint)
    {
        gl_BindFramebuffer(GL_FRAMEBUFFER, g_fbo);
        glViewport(0, 0, fbw, fbh);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (backdrop_fbo)
        {
            gl_BindFramebuffer(GL_READ_FRAMEBUFFER, backdrop_fbo);
            gl_BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            gl_BlitFramebuffer(0, 0, bw, bh, 0, 0, fbw, fbh, GL_COLOR_BUFFER_BIT,
                               GL_NEAREST);
            gl_BindFramebuffer(GL_FRAMEBUFFER, g_fbo);
        }
        else
            draw_quad(backdrop_tex, ImVec2(0.0f, 0.0f), io.DisplaySize);
        for (int i = 0; i < g_layer_count; ++i)
            draw_quad(g_layers[i].tex, g_layers[i].min, g_layers[i].max);
        g_fingerprint = fp;
        g_fbo_valid = true;
    }

    // Copy the composited shell into the current framebuffer.
    gl_BindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo);
    gl_BindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prev_fbo);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glDrawBuffer(prev_fbo != 0 ? GL_COLOR_ATTACHMENT0 : GL_BACK);
    gl_BlitFramebuffer(0, 0, fbw, fbh, 0, 0, fbw, fbh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl_BindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
    glReadBuffer((GLenum)prev_read);
    glDrawBuffer((GLenum)prev_draw);

    gl_UseProgram((GLuint)prev_prog);
    gl_BindVertexArray((GLuint)prev_vao);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    gl_ActiveTexture((GLenum)prev_active);
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    glScissor(prev_scissor[0], prev_scissor[1], prev_scissor[2], prev_scissor[3]);
    if (prev_blend)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    if (prev_scissor_en)
        glEnable(GL_SCISSOR_TEST);
    else
        glDisable(GL_SCISSOR_TEST);
    if (prev_depth_en)
        glEnable(GL_DEPTH_TEST);
    else
        glDisable(GL_DEPTH_TEST);
    return true;
}

void ui_shell_draw_layers_over()
{
    if (!enabled() || g_layer_count <= 0 || !ensure_shader())
        return;
    ImGuiIO &io = ImGui::GetIO();
    GLint prev_prog = 0, prev_vao = 0, prev_active = GL_TEXTURE0, prev_tex = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    gl_ActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_scissor_en = glIsEnabled(GL_SCISSOR_TEST);

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    gl_UseProgram(g_prog);
    gl_BindVertexArray(g_vao);
    gl_Uniform1i(u_tex, 0);
    gl_Uniform2f(u_disp, io.DisplaySize.x, io.DisplaySize.y);
    for (int i = 0; i < g_layer_count; ++i)
        draw_quad(g_layers[i].tex, g_layers[i].min, g_layers[i].max);

    gl_UseProgram((GLuint)prev_prog);
    gl_BindVertexArray((GLuint)prev_vao);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    gl_ActiveTexture((GLenum)prev_active);
    if (prev_blend)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    if (prev_scissor_en)
        glEnable(GL_SCISSOR_TEST);
    else
        glDisable(GL_SCISSOR_TEST);
}
