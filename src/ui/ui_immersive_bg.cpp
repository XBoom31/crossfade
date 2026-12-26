#include "ui_immersive_bg.h"

#include <SDL2/SDL.h>
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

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
#ifndef GL_FRAMEBUFFER_BINDING
#define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_ACTIVE_TEXTURE
#define GL_ACTIVE_TEXTURE 0x84E0
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_TEXTURE1
#define GL_TEXTURE1 0x84C1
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

typedef GLuint(APIENTRY *PFN_ibCreateShader)(GLenum);
typedef void(APIENTRY *PFN_ibShaderSource)(GLuint, GLsizei, const GLchar *const *,
                                          const GLint *);
typedef void(APIENTRY *PFN_ibCompileShader)(GLuint);
typedef void(APIENTRY *PFN_ibGetShaderiv)(GLuint, GLenum, GLint *);
typedef void(APIENTRY *PFN_ibGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void(APIENTRY *PFN_ibDeleteShader)(GLuint);
typedef GLuint(APIENTRY *PFN_ibCreateProgram)(void);
typedef void(APIENTRY *PFN_ibAttachShader)(GLuint, GLuint);
typedef void(APIENTRY *PFN_ibLinkProgram)(GLuint);
typedef void(APIENTRY *PFN_ibGetProgramiv)(GLuint, GLenum, GLint *);
typedef void(APIENTRY *PFN_ibGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void(APIENTRY *PFN_ibDeleteProgram)(GLuint);
typedef void(APIENTRY *PFN_ibUseProgram)(GLuint);
typedef GLint(APIENTRY *PFN_ibGetUniformLocation)(GLuint, const GLchar *);
typedef void(APIENTRY *PFN_ibUniform1f)(GLint, GLfloat);
typedef void(APIENTRY *PFN_ibUniform1i)(GLint, GLint);
typedef void(APIENTRY *PFN_ibUniform2f)(GLint, GLfloat, GLfloat);
typedef void(APIENTRY *PFN_ibUniform3f)(GLint, GLfloat, GLfloat, GLfloat);
typedef void(APIENTRY *PFN_ibGenVertexArrays)(GLsizei, GLuint *);
typedef void(APIENTRY *PFN_ibBindVertexArray)(GLuint);
typedef void(APIENTRY *PFN_ibDrawArrays)(GLenum, GLint, GLsizei);
typedef void(APIENTRY *PFN_ibActiveTexture)(GLenum);

namespace
{

PFN_ibCreateShader gl_CreateShader = nullptr;
PFN_ibShaderSource gl_ShaderSource = nullptr;
PFN_ibCompileShader gl_CompileShader = nullptr;
PFN_ibGetShaderiv gl_GetShaderiv = nullptr;
PFN_ibGetShaderInfoLog gl_GetShaderInfoLog = nullptr;
PFN_ibDeleteShader gl_DeleteShader = nullptr;
PFN_ibCreateProgram gl_CreateProgram = nullptr;
PFN_ibAttachShader gl_AttachShader = nullptr;
PFN_ibLinkProgram gl_LinkProgram = nullptr;
PFN_ibGetProgramiv gl_GetProgramiv = nullptr;
PFN_ibGetProgramInfoLog gl_GetProgramInfoLog = nullptr;
PFN_ibDeleteProgram gl_DeleteProgram = nullptr;
PFN_ibUseProgram gl_UseProgram = nullptr;
PFN_ibGetUniformLocation gl_GetUniformLocation = nullptr;
PFN_ibUniform1f gl_Uniform1f = nullptr;
PFN_ibUniform1i gl_Uniform1i = nullptr;
PFN_ibUniform2f gl_Uniform2f = nullptr;
PFN_ibUniform3f gl_Uniform3f = nullptr;
PFN_ibGenVertexArrays gl_GenVertexArrays = nullptr;
PFN_ibBindVertexArray gl_BindVertexArray = nullptr;
PFN_ibDrawArrays gl_DrawArrays = nullptr;
PFN_ibActiveTexture gl_ActiveTexture = nullptr;

GLuint g_prog = 0, g_vao = 0, g_grid_tex = 0;
int g_grid_w = 0, g_grid_h = 0;
int g_init_state = 0;
GLint u_fb = -1, u_disp = -1, u_origin = -1, u_view = -1;
GLint u_grid = -1, u_cover = -1, u_cover_uv0 = -1, u_cover_uv1 = -1,
      u_cover_alpha = -1, u_has_cover = -1;
GLint u_scrim_color = -1, u_scrim_alpha = -1;
GLint u_vig_color = -1, u_vig_alpha = -1, u_vig_size = -1;
GLint u_grid_dims = -1;

template <typename T>
bool load_fn(T &fn, const char *name)
{
    fn = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
    return fn != nullptr;
}

GLuint compile(GLenum type, const char *src)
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
        std::fprintf(stderr, "Immersive background shader compile failed: %s\n", log);
        gl_DeleteShader(sh);
        return 0;
    }
    return sh;
}

const char *kVertex = R"GLSL(#version 130
out vec2 v_uv;
void main()
{
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    v_uv = (p + 1.0) * 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

const char *kFragment = R"GLSL(#version 130
in vec2 v_uv;
out vec4 frag_color;
uniform vec2 u_fb;
uniform vec2 u_disp;
uniform vec2 u_origin;
uniform vec2 u_view;
uniform vec2 u_grid_dims;
uniform sampler2D u_grid;
uniform sampler2D u_cover;
uniform vec2 u_cover_uv0;
uniform vec2 u_cover_uv1;
uniform float u_cover_alpha;
uniform float u_has_cover;
uniform vec3 u_scrim_color;
uniform float u_scrim_alpha;
uniform vec3 u_vig_color;
uniform float u_vig_alpha;
uniform vec2 u_vig_size;
void main()
{
    // Top-down logical window coordinates, matching ImGui's draw space.
    vec2 p = vec2(gl_FragCoord.x / u_fb.x * u_disp.x,
                  (1.0 - gl_FragCoord.y / u_fb.y) * u_disp.y);
    vec2 t = (p - u_origin) / u_view;
    t = clamp(t, 0.0, 1.0);
    vec2 gt = (t * u_grid_dims + 0.5) / (u_grid_dims + 1.0);
    vec3 col = texture(u_grid, gt).rgb;
    if (u_has_cover > 0.5)
    {
        vec2 cuv = mix(u_cover_uv0, u_cover_uv1, vec2(t.x, t.y));
        vec4 cc = texture(u_cover, cuv);
        col = mix(col, cc.rgb, clamp(cc.a * u_cover_alpha, 0.0, 1.0));
    }
    col = mix(col, u_scrim_color, clamp(u_scrim_alpha, 0.0, 1.0));
    vec2 px = p - u_origin;
    float vw = max(u_vig_size.x, 1.0);
    float vh = max(u_vig_size.y, 1.0);
    float aT = u_vig_alpha * clamp(1.0 - px.y / vh, 0.0, 1.0);
    col = mix(col, u_vig_color, aT);
    float aB = u_vig_alpha * clamp(1.0 - (u_view.y - px.y) / vh, 0.0, 1.0);
    col = mix(col, u_vig_color, aB);
    float aL = u_vig_alpha * clamp(1.0 - px.x / vw, 0.0, 1.0);
    col = mix(col, u_vig_color, aL);
    float aR = u_vig_alpha * clamp(1.0 - (u_view.x - px.x) / vw, 0.0, 1.0);
    col = mix(col, u_vig_color, aR);
    frag_color = vec4(col, 1.0);
}
)GLSL";

void upload_grid(const ImmersiveBgParams &p)
{
    if (!p.grid || p.grid_cols <= 0 || p.grid_rows <= 0)
        return;
    const int w = p.grid_cols + 1;
    const int h = p.grid_rows + 1;
    if (g_grid_tex == 0)
    {
        glGenTextures(1, &g_grid_tex);
        if (!g_grid_tex)
            return;
    }
    glBindTexture(GL_TEXTURE_2D, g_grid_tex);
    if (g_grid_w != w || g_grid_h != h)
    {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        g_grid_w = w;
        g_grid_h = h;
    }
    std::vector<uint32_t> px((size_t)w * (size_t)h);
    for (int r = 0; r < h; ++r)
        for (int c = 0; c < w; ++c)
            px[(size_t)r * (size_t)w + (size_t)c] =
                ImGui::ColorConvertFloat4ToU32(p.grid[r * w + c]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 px.data());
}

} // namespace

namespace immersive_bg
{

bool available()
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
        load_fn(gl_Uniform1f, "glUniform1f") &&
        load_fn(gl_Uniform1i, "glUniform1i") &&
        load_fn(gl_Uniform2f, "glUniform2f") &&
        load_fn(gl_Uniform3f, "glUniform3f") &&
        load_fn(gl_GenVertexArrays, "glGenVertexArrays") &&
        load_fn(gl_BindVertexArray, "glBindVertexArray") &&
        load_fn(gl_DrawArrays, "glDrawArrays") &&
        load_fn(gl_ActiveTexture, "glActiveTexture");
    if (!loaded)
    {
        g_init_state = -1;
        return false;
    }
    const GLuint vs = compile(GL_VERTEX_SHADER, kVertex);
    const GLuint fs = compile(GL_FRAGMENT_SHADER, kFragment);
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
    GLint linked = GL_FALSE;
    gl_GetProgramiv(g_prog, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        char log[1024] = {0};
        gl_GetProgramInfoLog(g_prog, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "Immersive background shader link failed: %s\n", log);
        gl_DeleteProgram(g_prog);
        g_prog = 0;
        g_init_state = -1;
        return false;
    }
    u_fb = gl_GetUniformLocation(g_prog, "u_fb");
    u_disp = gl_GetUniformLocation(g_prog, "u_disp");
    u_origin = gl_GetUniformLocation(g_prog, "u_origin");
    u_view = gl_GetUniformLocation(g_prog, "u_view");
    u_grid_dims = gl_GetUniformLocation(g_prog, "u_grid_dims");
    u_grid = gl_GetUniformLocation(g_prog, "u_grid");
    u_cover = gl_GetUniformLocation(g_prog, "u_cover");
    u_cover_uv0 = gl_GetUniformLocation(g_prog, "u_cover_uv0");
    u_cover_uv1 = gl_GetUniformLocation(g_prog, "u_cover_uv1");
    u_cover_alpha = gl_GetUniformLocation(g_prog, "u_cover_alpha");
    u_has_cover = gl_GetUniformLocation(g_prog, "u_has_cover");
    u_scrim_color = gl_GetUniformLocation(g_prog, "u_scrim_color");
    u_scrim_alpha = gl_GetUniformLocation(g_prog, "u_scrim_alpha");
    u_vig_color = gl_GetUniformLocation(g_prog, "u_vig_color");
    u_vig_alpha = gl_GetUniformLocation(g_prog, "u_vig_alpha");
    u_vig_size = gl_GetUniformLocation(g_prog, "u_vig_size");
    gl_GenVertexArrays(1, &g_vao);
    g_init_state = 1;
    return true;
}

void draw_callback(const ImDrawList *, const ImDrawCmd *cmd)
{
    if (!cmd || !cmd->UserCallbackData || !available())
        return;
    const ImmersiveBgParams &p = *(const ImmersiveBgParams *)cmd->UserCallbackData;
    if (p.view_w <= 1.0f || p.view_h <= 1.0f)
        return;
    ImGuiIO &io = ImGui::GetIO();
    const float sx = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x
                                                         : 1.0f;
    const float sy = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y
                                                         : 1.0f;
    const float fbw = std::max(1.0f, io.DisplaySize.x * sx);
    const float fbh = std::max(1.0f, io.DisplaySize.y * sy);

    GLint prev_prog = 0, prev_vao = 0, prev_active = GL_TEXTURE0;
    GLint prev0 = 0, prev1 = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0}, prev_scissor[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_SCISSOR_BOX, prev_scissor);
    gl_ActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev0);
    gl_ActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev1);
    const GLboolean blend = glIsEnabled(GL_BLEND);
    const GLboolean depth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);

    if (p.grid && (p.grid_upload || g_grid_tex == 0 || g_grid_w != p.grid_cols + 1 ||
                   g_grid_h != p.grid_rows + 1))
    {
        upload_grid(p);
        if (p.grid_dirty)
            *p.grid_dirty = false;
    }

    glViewport(0, 0, (GLsizei)fbw, (GLsizei)fbh);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    gl_UseProgram(g_prog);
    gl_Uniform2f(u_fb, fbw, fbh);
    gl_Uniform2f(u_disp, p.disp_w, p.disp_h);
    gl_Uniform2f(u_origin, p.origin_x, p.origin_y);
    gl_Uniform2f(u_view, p.view_w, p.view_h);
    gl_Uniform2f(u_grid_dims, (float)p.grid_cols, (float)p.grid_rows);
    gl_Uniform1i(u_grid, 0);
    gl_Uniform1i(u_cover, 1);
    gl_Uniform2f(u_cover_uv0, p.cover_uv0x, p.cover_uv0y);
    gl_Uniform2f(u_cover_uv1, p.cover_uv1x, p.cover_uv1y);
    gl_Uniform1f(u_cover_alpha, p.cover_alpha);
    gl_Uniform1f(u_has_cover, p.cover_tex && p.cover_alpha > 0.0005f ? 1.0f : 0.0f);
    gl_Uniform3f(u_scrim_color, p.scrim_color.x, p.scrim_color.y, p.scrim_color.z);
    gl_Uniform1f(u_scrim_alpha, p.scrim_alpha);
    gl_Uniform3f(u_vig_color, p.vignette_color.x, p.vignette_color.y,
                 p.vignette_color.z);
    gl_Uniform1f(u_vig_alpha, p.vignette_alpha);
    gl_Uniform2f(u_vig_size, p.vignette_w, p.vignette_h);
    gl_ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_grid_tex);
    gl_ActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, p.cover_tex ? p.cover_tex : g_grid_tex);
    gl_BindVertexArray(g_vao);
    gl_DrawArrays(GL_TRIANGLES, 0, 3);

    gl_ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev0);
    gl_ActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev1);
    gl_ActiveTexture((GLenum)prev_active);
    gl_UseProgram((GLuint)prev_prog);
    gl_BindVertexArray((GLuint)prev_vao);
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    glScissor(prev_scissor[0], prev_scissor[1], prev_scissor[2], prev_scissor[3]);
    if (blend)
        glEnable(GL_BLEND);
    if (depth)
        glEnable(GL_DEPTH_TEST);
    if (scissor)
        glEnable(GL_SCISSOR_TEST);
}

} // namespace immersive_bg
