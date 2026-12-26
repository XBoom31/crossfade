#include "ui_immersive_glow.h"

#include <SDL2/SDL.h>
#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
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
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif

typedef GLuint(APIENTRY *PFN_igCreateShader)(GLenum);
typedef void(APIENTRY *PFN_igShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
typedef void(APIENTRY *PFN_igCompileShader)(GLuint);
typedef void(APIENTRY *PFN_igGetShaderiv)(GLuint, GLenum, GLint *);
typedef void(APIENTRY *PFN_igGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void(APIENTRY *PFN_igDeleteShader)(GLuint);
typedef GLuint(APIENTRY *PFN_igCreateProgram)(void);
typedef void(APIENTRY *PFN_igAttachShader)(GLuint, GLuint);
typedef void(APIENTRY *PFN_igLinkProgram)(GLuint);
typedef void(APIENTRY *PFN_igGetProgramiv)(GLuint, GLenum, GLint *);
typedef void(APIENTRY *PFN_igGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void(APIENTRY *PFN_igDeleteProgram)(GLuint);
typedef void(APIENTRY *PFN_igUseProgram)(GLuint);
typedef GLint(APIENTRY *PFN_igGetUniformLocation)(GLuint, const GLchar *);
typedef void(APIENTRY *PFN_igUniform1f)(GLint, GLfloat);
typedef void(APIENTRY *PFN_igUniform1i)(GLint, GLint);
typedef void(APIENTRY *PFN_igUniform2f)(GLint, GLfloat, GLfloat);
typedef void(APIENTRY *PFN_igUniform3f)(GLint, GLfloat, GLfloat, GLfloat);
typedef void(APIENTRY *PFN_igGenVertexArrays)(GLsizei, GLuint *);
typedef void(APIENTRY *PFN_igBindVertexArray)(GLuint);
typedef void(APIENTRY *PFN_igDrawArrays)(GLenum, GLint, GLsizei);
typedef void(APIENTRY *PFN_igGenFramebuffers)(GLsizei, GLuint *);
typedef void(APIENTRY *PFN_igBindFramebuffer)(GLenum, GLuint);
typedef void(APIENTRY *PFN_igFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum(APIENTRY *PFN_igCheckFramebufferStatus)(GLenum);
typedef void(APIENTRY *PFN_igDeleteFramebuffers)(GLsizei, const GLuint *);
typedef void(APIENTRY *PFN_igActiveTexture)(GLenum);
typedef void(APIENTRY *PFN_igBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);

namespace
{

PFN_igCreateShader gl_CreateShader = nullptr;
PFN_igShaderSource gl_ShaderSource = nullptr;
PFN_igCompileShader gl_CompileShader = nullptr;
PFN_igGetShaderiv gl_GetShaderiv = nullptr;
PFN_igGetShaderInfoLog gl_GetShaderInfoLog = nullptr;
PFN_igDeleteShader gl_DeleteShader = nullptr;
PFN_igCreateProgram gl_CreateProgram = nullptr;
PFN_igAttachShader gl_AttachShader = nullptr;
PFN_igLinkProgram gl_LinkProgram = nullptr;
PFN_igGetProgramiv gl_GetProgramiv = nullptr;
PFN_igGetProgramInfoLog gl_GetProgramInfoLog = nullptr;
PFN_igDeleteProgram gl_DeleteProgram = nullptr;
PFN_igUseProgram gl_UseProgram = nullptr;
PFN_igGetUniformLocation gl_GetUniformLocation = nullptr;
PFN_igUniform1f gl_Uniform1f = nullptr;
PFN_igUniform1i gl_Uniform1i = nullptr;
PFN_igUniform2f gl_Uniform2f = nullptr;
PFN_igUniform3f gl_Uniform3f = nullptr;
PFN_igGenVertexArrays gl_GenVertexArrays = nullptr;
PFN_igBindVertexArray gl_BindVertexArray = nullptr;
PFN_igDrawArrays gl_DrawArrays = nullptr;
PFN_igGenFramebuffers gl_GenFramebuffers = nullptr;
PFN_igBindFramebuffer gl_BindFramebuffer = nullptr;
PFN_igFramebufferTexture2D gl_FramebufferTexture2D = nullptr;
PFN_igCheckFramebufferStatus gl_CheckFramebufferStatus = nullptr;
PFN_igDeleteFramebuffers gl_DeleteFramebuffers = nullptr;
PFN_igActiveTexture gl_ActiveTexture = nullptr;
PFN_igBlendFuncSeparate gl_BlendFuncSeparate = nullptr;

GLuint g_glow_prog = 0, g_comp_prog = 0, g_vao = 0, g_radial_tex = 0;
GLuint g_fbo = 0, g_tex = 0;
int g_fbo_w = 0, g_fbo_h = 0;
int g_init_state = 0;
GLint u_center = -1, u_radius = -1, u_disp = -1, u_color = -1, u_peak = -1,
      u_radial = -1;
GLint c_tex = -1;

template <typename T>
bool load(T &fn, const char *name)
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
        std::fprintf(stderr, "Immersive glow shader compile failed: %s\n", log);
        gl_DeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint link(const char *vs_src, const char *fs_src)
{
    const GLuint vs = compile(GL_VERTEX_SHADER, vs_src);
    const GLuint fs = compile(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs)
    {
        if (vs)
            gl_DeleteShader(vs);
        if (fs)
            gl_DeleteShader(fs);
        return 0;
    }
    const GLuint prog = gl_CreateProgram();
    gl_AttachShader(prog, vs);
    gl_AttachShader(prog, fs);
    gl_LinkProgram(prog);
    gl_DeleteShader(vs);
    gl_DeleteShader(fs);
    GLint ok = GL_FALSE;
    gl_GetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {0};
        gl_GetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        std::fprintf(stderr, "Immersive glow shader link failed: %s\n", log);
        gl_DeleteProgram(prog);
        return 0;
    }
    return prog;
}

bool make_radial_texture()
{
    // Normalised soft_glow profile: ring-interpolated (1-u)^2 over the trimmed
    // disk (6 rings). The shader multiplies by each glow's own peak alpha.
    constexpr int N = 128;
    constexpr int kRings = 6;
    std::vector<unsigned char> px((size_t)N * N * 4);
    for (int y = 0; y < N; ++y)
    {
        for (int x = 0; x < N; ++x)
        {
            const float lx = ((float)x + 0.5f) / (float)N * 2.0f - 1.0f;
            const float ly = ((float)y + 0.5f) / (float)N * 2.0f - 1.0f;
            const float s = std::sqrt(lx * lx + ly * ly);
            float f = 0.0f;
            if (s < 1.0f)
            {
                const float q = s * (float)kRings;
                const float fl = std::floor(q);
                const float frac = q - fl;
                const float t0 = fl / (float)kRings;
                const float t1 = (fl + 1.0f) / (float)kRings;
                const float a0 = (1.0f - t0) * (1.0f - t0);
                const float a1 = (1.0f - t1) * (1.0f - t1);
                f = a0 + (a1 - a0) * frac;
            }
            const unsigned char v = (unsigned char)std::lround(std::clamp(f, 0.0f, 1.0f) * 255.0f);
            const size_t o = ((size_t)y * N + (size_t)x) * 4;
            px[o + 0] = v;
            px[o + 1] = v;
            px[o + 2] = v;
            px[o + 3] = 255;
        }
    }
    glGenTextures(1, &g_radial_tex);
    if (!g_radial_tex)
        return false;
    glBindTexture(GL_TEXTURE_2D, g_radial_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, N, N, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}

bool ensure_target(int w, int h)
{
    if (g_fbo && g_tex && g_fbo_w == w && g_fbo_h == h)
        return true;
    if (g_fbo)
    {
        gl_DeleteFramebuffers(1, &g_fbo);
        g_fbo = 0;
    }
    if (g_tex)
    {
        glDeleteTextures(1, &g_tex);
        g_tex = 0;
    }
    GLint prev_fbo = 0, prev_tex = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGenTextures(1, &g_tex);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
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
        g_fbo = 0;
        glDeleteTextures(1, &g_tex);
        g_tex = 0;
        return false;
    }
    g_fbo_w = w;
    g_fbo_h = h;
    return true;
}

} // namespace

namespace immersive_glow
{

bool available()
{
    if (g_init_state != 0)
        return g_init_state > 0;
    const bool loaded =
        load(gl_CreateShader, "glCreateShader") &&
        load(gl_ShaderSource, "glShaderSource") &&
        load(gl_CompileShader, "glCompileShader") &&
        load(gl_GetShaderiv, "glGetShaderiv") &&
        load(gl_GetShaderInfoLog, "glGetShaderInfoLog") &&
        load(gl_DeleteShader, "glDeleteShader") &&
        load(gl_CreateProgram, "glCreateProgram") &&
        load(gl_AttachShader, "glAttachShader") &&
        load(gl_LinkProgram, "glLinkProgram") &&
        load(gl_GetProgramiv, "glGetProgramiv") &&
        load(gl_GetProgramInfoLog, "glGetProgramInfoLog") &&
        load(gl_DeleteProgram, "glDeleteProgram") &&
        load(gl_UseProgram, "glUseProgram") &&
        load(gl_GetUniformLocation, "glGetUniformLocation") &&
        load(gl_Uniform1f, "glUniform1f") &&
        load(gl_Uniform1i, "glUniform1i") &&
        load(gl_Uniform2f, "glUniform2f") &&
        load(gl_Uniform3f, "glUniform3f") &&
        load(gl_GenVertexArrays, "glGenVertexArrays") &&
        load(gl_BindVertexArray, "glBindVertexArray") &&
        load(gl_DrawArrays, "glDrawArrays") &&
        load(gl_GenFramebuffers, "glGenFramebuffers") &&
        load(gl_BindFramebuffer, "glBindFramebuffer") &&
        load(gl_FramebufferTexture2D, "glFramebufferTexture2D") &&
        load(gl_CheckFramebufferStatus, "glCheckFramebufferStatus") &&
        load(gl_DeleteFramebuffers, "glDeleteFramebuffers") &&
        load(gl_ActiveTexture, "glActiveTexture") &&
        load(gl_BlendFuncSeparate, "glBlendFuncSeparate");
    if (!loaded)
    {
        g_init_state = -1;
        return false;
    }
    static const char *kGlowVert = R"GLSL(#version 130
uniform vec2 u_center;
uniform float u_radius;
uniform vec2 u_disp;
out vec2 v_local;
void main()
{
    vec2 q = vec2((gl_VertexID & 1) == 0 ? -1.0 : 1.0,
                  (gl_VertexID & 2) == 0 ? -1.0 : 1.0);
    v_local = q;
    vec2 p = u_center + q * u_radius;
    gl_Position = vec4(p.x / u_disp.x * 2.0 - 1.0,
                       1.0 - p.y / u_disp.y * 2.0, 0.0, 1.0);
}
)GLSL";
    static const char *kGlowFrag = R"GLSL(#version 130
in vec2 v_local;
out vec4 frag_color;
uniform sampler2D u_radial;
uniform vec3 u_color;
uniform float u_peak;
void main()
{
    float a = u_peak * texture(u_radial, v_local * 0.5 + 0.5).r;
    frag_color = vec4(u_color, a);
}
)GLSL";
    static const char *kCompVert = R"GLSL(#version 130
out vec2 v_uv;
void main()
{
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    v_uv = (p + 1.0) * 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";
    static const char *kCompFrag = R"GLSL(#version 130
in vec2 v_uv;
out vec4 frag_color;
uniform sampler2D u_tex;
void main()
{
    frag_color = texture(u_tex, v_uv);
}
)GLSL";
    g_glow_prog = link(kGlowVert, kGlowFrag);
    g_comp_prog = link(kCompVert, kCompFrag);
    if (!g_glow_prog || !g_comp_prog || !make_radial_texture())
    {
        if (g_glow_prog)
            gl_DeleteProgram(g_glow_prog);
        if (g_comp_prog)
            gl_DeleteProgram(g_comp_prog);
        g_glow_prog = g_comp_prog = 0;
        g_init_state = -1;
        return false;
    }
    u_center = gl_GetUniformLocation(g_glow_prog, "u_center");
    u_radius = gl_GetUniformLocation(g_glow_prog, "u_radius");
    u_disp = gl_GetUniformLocation(g_glow_prog, "u_disp");
    u_color = gl_GetUniformLocation(g_glow_prog, "u_color");
    u_peak = gl_GetUniformLocation(g_glow_prog, "u_peak");
    u_radial = gl_GetUniformLocation(g_glow_prog, "u_radial");
    c_tex = gl_GetUniformLocation(g_comp_prog, "u_tex");
    gl_GenVertexArrays(1, &g_vao);
    g_init_state = 1;
    return true;
}

void add(ImmersiveGlowBatch &batch, ImVec2 centre, float radius, const ImVec4 &color,
         float peak)
{
    if (radius <= 0.5f || peak <= 0.0005f || batch.count >= 16)
        return;
    ImmersiveGlowItem &it = batch.items[batch.count++];
    it.centre = centre;
    it.radius = radius;
    it.color = color;
    it.peak = peak;
}

void draw_callback(const ImDrawList *, const ImDrawCmd *cmd)
{
    if (!cmd || !cmd->UserCallbackData || !available())
        return;
    const ImmersiveGlowBatch &batch = *(const ImmersiveGlowBatch *)cmd->UserCallbackData;
    if (batch.count <= 0)
        return;
    ImGuiIO &io = ImGui::GetIO();
    const int fbw = (int)(io.DisplaySize.x * io.DisplayFramebufferScale.x);
    const int fbh = (int)(io.DisplaySize.y * io.DisplayFramebufferScale.y);
    if (fbw < 4 || fbh < 4)
        return;
    const int lw = std::max(2, (fbw + 1) / 2);
    const int lh = std::max(2, (fbh + 1) / 2);
    if (!ensure_target(lw, lh))
        return;

    GLint prev_fbo = 0, prev_viewport[4] = {0, 0, 0, 0},
          prev_scissor[4] = {0, 0, 0, 0};
    GLint prev_prog = 0, prev_vao = 0, prev_active = GL_TEXTURE0, prev_tex = 0;
    GLint prev_src_rgb = 0, prev_dst_rgb = 0, prev_src_a = 0, prev_dst_a = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);
    glGetIntegerv(GL_SCISSOR_BOX, prev_scissor);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prev_src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prev_dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prev_src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prev_dst_a);
    const GLboolean prev_blend = glIsEnabled(GL_BLEND);
    const GLboolean prev_scissor_en = glIsEnabled(GL_SCISSOR_TEST);

    gl_BindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glViewport(0, 0, lw, lh);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    gl_BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE,
                         GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    gl_UseProgram(g_glow_prog);
    gl_Uniform2f(u_disp, io.DisplaySize.x, io.DisplaySize.y);
    gl_Uniform1i(u_radial, 0);
    gl_ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_radial_tex);
    gl_BindVertexArray(g_vao);
    for (int i = 0; i < batch.count; ++i)
    {
        const ImmersiveGlowItem &it = batch.items[i];
        const float tail = std::clamp(
            1.0f - std::sqrt(0.5f / (255.0f * std::max(it.peak, 0.0001f))), 0.25f, 1.0f);
        gl_Uniform2f(u_center, it.centre.x, it.centre.y);
        gl_Uniform1f(u_radius, it.radius * tail);
        gl_Uniform3f(u_color, it.color.x, it.color.y, it.color.z);
        gl_Uniform1f(u_peak, it.peak);
        gl_DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    gl_BindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);
    gl_UseProgram(g_comp_prog);
    gl_ActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    gl_Uniform1i(c_tex, 0);
    gl_BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl_DrawArrays(GL_TRIANGLES, 0, 3);

    gl_ActiveTexture((GLenum)prev_active);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    gl_UseProgram((GLuint)prev_prog);
    gl_BindVertexArray((GLuint)prev_vao);
    gl_BlendFuncSeparate((GLenum)prev_src_rgb, (GLenum)prev_dst_rgb,
                         (GLenum)prev_src_a, (GLenum)prev_dst_a);
    if (prev_blend)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    glScissor(prev_scissor[0], prev_scissor[1], prev_scissor[2], prev_scissor[3]);
    if (prev_scissor_en)
        glEnable(GL_SCISSOR_TEST);
    else
        glDisable(GL_SCISSOR_TEST);
}

} // namespace immersive_glow
