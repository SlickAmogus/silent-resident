/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sr_ui_gl.c - Silent Resident GL overlay backend: program, batched quads,
 * RE1 texture cache and the 320x240 -> viewport mapping.
 *
 * Same constraints as pc_confirm_dialog.c (copied, not shared, on purpose):
 *   - own LEGACY-GLSL program / VAO / VBO, every touched GL state saved and
 *     restored, including the program (PsyCross caches the bound program and
 *     skips glUseProgram) and the blend equation (PsyCross leaves
 *     GL_FUNC_REVERSE_SUBTRACT latched, which turns overlays into black slabs);
 *   - vertex attribs re-asserted on every bind, never trusted to the VAO;
 *   - GL work only inside Draw (post-capture), so RE textures are decoded and
 *     uploaded lazily here, never on the game thread.
 * RE UI is pixel art at 320x240, so every texture is GL_NEAREST and quads are
 * batched (one draw per texture run) because the status screen alone is ~150
 * sprites plus per-pixel ECG lines.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>
#include <PsyX/common/glad.h>
#include <PsyX/PsyX_backend.h>

#include "sr.h"
#include "sr_ui_internal.h"
#include "sh_log.h"

SrUiMap g_SrUiMap;

/* ------------------------------------------------------------------ */
/* Program + batch                                                     */
/* ------------------------------------------------------------------ */

#define SRUI_FLOATS_PER_VERT 8 /* x y u v r g b a */
#define SRUI_MAX_QUADS       2048
#define SRUI_GARBAGE         32

static GLuint s_prog, s_vao, s_vbo;
static int    s_glReady; /* 0 untried, 1 ok, -1 failed */
static GLuint s_texWhiteId;
static SrUiTex s_white;

static float  s_batch[SRUI_MAX_QUADS * 6 * SRUI_FLOATS_PER_VERT];
static int    s_batchQuads;
static GLuint s_batchTex;

static GLuint s_garbage[SRUI_GARBAGE];
static int    s_garbageCount;

static int s_clipOn;
static int s_clip[4];

/* Saved state (Begin/End). */
static GLint     s_prevProg, s_prevVao, s_prevBuf, s_prevTex, s_prevUnit, s_prevAlign;
static GLint     s_prevSrcRgb, s_prevDstRgb, s_prevSrcA, s_prevDstA, s_prevEqRgb, s_prevEqA;
static GLboolean s_prevBlend, s_prevDepth, s_prevCull, s_prevScissor;
static int       s_inFrame;

static GLuint srui_make_shader(GLenum type, const char* src)
{
    GLuint sh = glCreateShader(type);
    GLint  ok = 0;
    const char* parts[2] = { PsyX_Shader_Preamble(type == GL_FRAGMENT_SHADER, PSYX_GLSL_LEGACY), src };
    glShaderSource(sh, 2, parts, NULL);
    glCompileShader(sh);
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[512];
        glGetShaderInfoLog(sh, (GLsizei)sizeof(log), NULL, log);
        SH_DBG("[SR] ui shader failed: %s", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static void srui_gl_init(void)
{
    static const char* vs_src =
        "attribute vec2 a_pos;\n"
        "attribute vec2 a_uv;\n"
        "attribute vec4 a_col;\n"
        "varying vec2 v_uv;\n"
        "varying vec4 v_col;\n"
        "void main() { v_uv = a_uv; v_col = a_col; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
    static const char* fs_src =
        "#ifdef GL_ES\n"
        "precision mediump float;\n"
        "#endif\n"
        "varying vec2 v_uv;\n"
        "varying vec4 v_col;\n"
        "uniform sampler2D u_tex;\n"
        "void main() { gl_FragColor = texture2D(u_tex, v_uv) * v_col; }\n";

    GLuint vs, fs;
    GLint  ok = 0, prevVao = 0, prevBuf = 0, prevProg = 0;

    s_glReady = -1;
    vs = srui_make_shader(GL_VERTEX_SHADER, vs_src);
    fs = srui_make_shader(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs)
    {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return;
    }

    s_prog = glCreateProgram();
    glAttachShader(s_prog, vs);
    glAttachShader(s_prog, fs);
    glBindAttribLocation(s_prog, 0, "a_pos");
    glBindAttribLocation(s_prog, 1, "a_uv");
    glBindAttribLocation(s_prog, 2, "a_col");
    glLinkProgram(s_prog);
    glGetProgramiv(s_prog, GL_LINK_STATUS, &ok);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!ok)
    {
        char log[512];
        glGetProgramInfoLog(s_prog, (GLsizei)sizeof(log), NULL, log);
        SH_DBG("[SR] ui link failed: %s", log);
        glDeleteProgram(s_prog);
        s_prog = 0;
        return;
    }
    /* PsyCross's program cache: put back whatever it believes is bound. */
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glUseProgram(s_prog);
    glUniform1i(glGetUniformLocation(s_prog, "u_tex"), 0);
    glUseProgram((GLuint)prevProg);

    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);
    glGenVertexArrays(1, &s_vao);
    glBindVertexArray(s_vao);
    glGenBuffers(1, &s_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(s_batch), NULL, GL_DYNAMIC_DRAW);
    glBindVertexArray((GLuint)prevVao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prevBuf);
    s_glReady = 1;
}

unsigned int SrUiGl_Upload(const uint8_t* rgba, int w, int h)
{
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return t;
}

void SrUiGl_Retire(unsigned int texId)
{
    if (!texId)
        return;
    if (s_garbageCount < SRUI_GARBAGE)
        s_garbage[s_garbageCount++] = texId;
    else
        glDeleteTextures(1, &texId); /* only ever called on the render thread */
}

static void srui_gl_pump(void)
{
    int i;
    for (i = 0; i < s_garbageCount; i++)
        glDeleteTextures(1, &s_garbage[i]);
    s_garbageCount = 0;
}

static void srui_bind_layout(void)
{
    glUseProgram(s_prog);
    glBindVertexArray(s_vao);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, SRUI_FLOATS_PER_VERT * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, SRUI_FLOATS_PER_VERT * sizeof(float), (void*)(2 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, SRUI_FLOATS_PER_VERT * sizeof(float), (void*)(4 * sizeof(float)));
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
}

void SrUiGl_Rebind(void)
{
    if (!s_inFrame)
        return;
    srui_bind_layout();
}

/* Binds the batch's own texture at draw time, so uploads or foreign binds
 * between pushes cannot leak into the pending quads. */
void SrUiGl_Flush(void)
{
    if (!s_inFrame || s_batchQuads <= 0)
        return;
    glBindTexture(GL_TEXTURE_2D, s_batchTex);
    /* Orphan + refill: the driver never stalls on the previous batch. */
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(s_batchQuads * 6 * SRUI_FLOATS_PER_VERT * sizeof(float)), s_batch,
                 GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, s_batchQuads * 6);
    s_batchQuads = 0;
}

int SrUiGl_Begin(void)
{
    GLint vp[4];

    if (s_glReady == 0)
        srui_gl_init();
    if (s_glReady != 1)
        return 0;

    glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[2] <= 0 || vp[3] <= 0)
        return 0;

    glGetIntegerv(GL_CURRENT_PROGRAM, &s_prevProg);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &s_prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &s_prevBuf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &s_prevUnit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &s_prevTex);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &s_prevAlign);
    glGetIntegerv(GL_BLEND_SRC_RGB, &s_prevSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &s_prevDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &s_prevSrcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &s_prevDstA);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &s_prevEqRgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &s_prevEqA);
    s_prevBlend   = glIsEnabled(GL_BLEND);
    s_prevDepth   = glIsEnabled(GL_DEPTH_TEST);
    s_prevCull    = glIsEnabled(GL_CULL_FACE);
    s_prevScissor = glIsEnabled(GL_SCISSOR_TEST);

    s_inFrame = 1;
    srui_gl_pump();

    if (!s_texWhiteId)
    {
        static const uint8_t one[4] = { 255, 255, 255, 255 };
        s_texWhiteId = SrUiGl_Upload(one, 1, 1);
        s_white.id = s_texWhiteId;
        s_white.w = s_white.h = 1;
    }

    g_SrUiMap.vpX = vp[0];
    g_SrUiMap.vpY = vp[1];
    g_SrUiMap.vpW = vp[2];
    g_SrUiMap.vpH = vp[3];
    g_SrUiMap.s   = (float)vp[2] / 320.0f;
    if ((float)vp[3] / 240.0f < g_SrUiMap.s)
        g_SrUiMap.s = (float)vp[3] / 240.0f;
    g_SrUiMap.ox = ((float)vp[2] - 320.0f * g_SrUiMap.s) * 0.5f;
    g_SrUiMap.oy = ((float)vp[3] - 240.0f * g_SrUiMap.s) * 0.5f;

    s_batchQuads = 0;
    s_clipOn     = 0;
    srui_bind_layout();
    return 1;
}

void SrUiGl_End(void)
{
    if (!s_inFrame)
        return;
    SrUiGl_Flush();
    s_inFrame = 0;

    glBindTexture(GL_TEXTURE_2D, (GLuint)s_prevTex);
    glActiveTexture((GLenum)s_prevUnit);
    glPixelStorei(GL_UNPACK_ALIGNMENT, s_prevAlign);
    glBlendEquationSeparate((GLenum)s_prevEqRgb, (GLenum)s_prevEqA);
    glBlendFuncSeparate((GLenum)s_prevSrcRgb, (GLenum)s_prevDstRgb, (GLenum)s_prevSrcA, (GLenum)s_prevDstA);
    if (s_prevBlend)   glEnable(GL_BLEND);   else glDisable(GL_BLEND);
    if (s_prevDepth)   glEnable(GL_DEPTH_TEST);
    if (s_prevCull)    glEnable(GL_CULL_FACE);
    if (s_prevScissor) glEnable(GL_SCISSOR_TEST);
    glUseProgram((GLuint)s_prevProg);
    glBindVertexArray((GLuint)s_prevVao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)s_prevBuf);
}

/* ------------------------------------------------------------------ */
/* Quads                                                               */
/* ------------------------------------------------------------------ */

static void srui_vert(float* v, float x, float y, float u, float t, float r, float g, float b, float a)
{
    /* RE pixel (top-left origin) -> NDC of the current viewport. */
    v[0] = -1.0f + 2.0f * (g_SrUiMap.ox + x * g_SrUiMap.s) / (float)g_SrUiMap.vpW;
    v[1] = 1.0f - 2.0f * (g_SrUiMap.oy + y * g_SrUiMap.s) / (float)g_SrUiMap.vpH;
    v[2] = u;
    v[3] = t;
    v[4] = r;
    v[5] = g;
    v[6] = b;
    v[7] = a;
}

/* Corners in RE pixels with their texture coordinates (normalised). */
static void srui_push(GLuint tex, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
                      float r, float g, float b, float a)
{
    float* q;

    if (!s_inFrame || !tex || a <= 0.0f)
        return;

    if (s_clipOn)
    {
        float cx0 = (float)s_clip[0], cy0 = (float)s_clip[1], cx1 = (float)s_clip[2], cy1 = (float)s_clip[3];
        float w = x1 - x0, h = y1 - y0;
        if (w <= 0.0f || h <= 0.0f)
            return;
        if (x0 < cx0) { u0 += (u1 - u0) * (cx0 - x0) / w; x0 = cx0; }
        if (x1 > cx1) { u1 -= (u1 - u0) * (x1 - cx1) / (x1 - x0); x1 = cx1; }
        if (y0 < cy0) { v0 += (v1 - v0) * (cy0 - y0) / h; y0 = cy0; }
        if (y1 > cy1) { v1 -= (v1 - v0) * (y1 - cy1) / (y1 - y0); y1 = cy1; }
        if (x1 <= x0 || y1 <= y0)
            return;
    }

    if (tex != s_batchTex || s_batchQuads >= SRUI_MAX_QUADS)
    {
        SrUiGl_Flush();
        s_batchTex = tex;
    }
    q = &s_batch[s_batchQuads * 6 * SRUI_FLOATS_PER_VERT];
    srui_vert(q + 0 * SRUI_FLOATS_PER_VERT, x0, y0, u0, v0, r, g, b, a);
    srui_vert(q + 1 * SRUI_FLOATS_PER_VERT, x0, y1, u0, v1, r, g, b, a);
    srui_vert(q + 2 * SRUI_FLOATS_PER_VERT, x1, y0, u1, v0, r, g, b, a);
    srui_vert(q + 3 * SRUI_FLOATS_PER_VERT, x1, y0, u1, v0, r, g, b, a);
    srui_vert(q + 4 * SRUI_FLOATS_PER_VERT, x0, y1, u0, v1, r, g, b, a);
    srui_vert(q + 5 * SRUI_FLOATS_PER_VERT, x1, y1, u1, v1, r, g, b, a);
    s_batchQuads++;
}

void SrUiGl_Blit(const SrUiTex* t, int u, int v, int w, int h, float x, float y, float dw, float dh, int flags,
                 float r, float g, float b, float a)
{
    float u0, u1, v0, v1, tmp;

    if (!t || !t->id || w <= 0 || h <= 0 || t->w <= 0 || t->h <= 0)
        return;
    u0 = (float)u / (float)t->w;
    u1 = (float)(u + w) / (float)t->w;
    v0 = (float)v / (float)t->h;
    v1 = (float)(v + h) / (float)t->h;
    if (flags & SRUI_FLIPH) { tmp = u0; u0 = u1; u1 = tmp; }
    if (flags & SRUI_FLIPV) { tmp = v0; v0 = v1; v1 = tmp; }
    srui_push(t->id, x, y, x + dw, y + dh, u0, v0, u1, v1, r, g, b, a);
}

void SrUiGl_Sprite(const SrUiTex* t, int u, int v, int w, int h, float x, float y)
{
    SrUiGl_Blit(t, u, v, w, h, x, y, (float)w, (float)h, 0, 1.0f, 1.0f, 1.0f, 1.0f);
}

void SrUiGl_Rect(float x, float y, float w, float h, float r, float g, float b, float a)
{
    if (w <= 0.0f || h <= 0.0f)
        return;
    srui_push(s_white.id, x, y, x + w, y + h, 0.0f, 0.0f, 1.0f, 1.0f, r, g, b, a);
}

void SrUiGl_Line(int x0, int y0, int x1, int y1, float r, float g, float b, float a)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    for (;;)
    {
        SrUiGl_Rect((float)x0, (float)y0, 1.0f, 1.0f, r, g, b, a);
        if (x0 == x1 && y0 == y1)
            break;
        {
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }
}

void SrUiGl_FillScreen(float r, float g, float b, float a)
{
    float* q;
    int    i;
    static const float c[6][2] = { { -1, 1 }, { -1, -1 }, { 1, 1 }, { 1, 1 }, { -1, -1 }, { 1, -1 } };

    if (!s_inFrame || a <= 0.0f)
        return;
    if (s_white.id != s_batchTex || s_batchQuads >= SRUI_MAX_QUADS)
    {
        SrUiGl_Flush();
        s_batchTex = s_white.id;
    }
    q = &s_batch[s_batchQuads * 6 * SRUI_FLOATS_PER_VERT];
    for (i = 0; i < 6; i++)
    {
        float* v = q + i * SRUI_FLOATS_PER_VERT;
        v[0] = c[i][0]; v[1] = c[i][1]; v[2] = 0.0f; v[3] = 0.0f;
        v[4] = r; v[5] = g; v[6] = b; v[7] = a;
    }
    s_batchQuads++;
}

void SrUiGl_SetClip(int x0, int y0, int x1, int y1)
{
    s_clipOn  = 1;
    s_clip[0] = x0;
    s_clip[1] = y0;
    s_clip[2] = x1;
    s_clip[3] = y1;
}

void SrUiGl_ClearClip(void)
{
    s_clipOn = 0;
}

/* ------------------------------------------------------------------ */
/* RE1 texture cache                                                   */
/* ------------------------------------------------------------------ */

enum { SRUI_KIND_TIM = 0, SRUI_KIND_PIX16, SRUI_KIND_ICONS };

typedef struct
{
    const char* rel;
    int         kind;
    int         clutRow;
} SrUiTexDesc;

/* CLUT rows mirror Resident-Duke tools/re1_ui_assets.py and death_assets.py
 * (row 0 everywhere; the icon sheets use STATUS.TIM row 2), which were checked
 * against the running game. */
static const SrUiTexDesc kTexDesc[SRT_COUNT] = {
    { "Data/STATUS.TIM",   SRUI_KIND_TIM,   0 },
    { "Data/BLUE.TIM",     SRUI_KIND_TIM,   0 },
    { "Data/Statface.tim", SRUI_KIND_TIM,   0 },
    { "Data/ITEMBOXn.TIM", SRUI_KIND_TIM,   0 },
    { "Data/fontus.tim",   SRUI_KIND_TIM,   0 },
    { "Data/DIED.TIM",     SRUI_KIND_TIM,   0 },
    { "Data/TITLE.PIX",    SRUI_KIND_PIX16, 0 },
    { "Data/t_press.tim",  SRUI_KIND_TIM,   0 },
    { "Data/TYPE00.TIM",   SRUI_KIND_TIM,   0 },
    { "Data/ITEM_ALL.PIX", SRUI_KIND_ICONS, 2 },
    { "Data/ITEM_MIX.PIX", SRUI_KIND_ICONS, 2 },
};

static SrUiTex s_tex[SRT_COUNT];
static int     s_texTried[SRT_COUNT];
static int     s_iconCount[2];

extern const char* PcPort_GetGameDataPath(void);
extern unsigned char* stbi_load_from_memory(const unsigned char* buffer, int len, int* x, int* y, int* comp,
                                            int req_comp);
extern void stbi_image_free(void* retval_from_stbi_load);

/* The title background can be the player's own art instead of RE1's: any PNG
 * size, stretched over the 320x240 frame and filtered, since it is usually
 * drawn larger than RE's pixels. Not RE data, so it lives outside re1_path. */
int SrUiGl_TitleOverridePath(char* out, size_t outSize)
{
    const char* gd = PcPort_GetGameDataPath();
    FILE*       f;

    snprintf(out, outSize, "%s/silentresident/title.png", (gd != NULL && gd[0] != '\0') ? gd : "gamedata");
    f = fopen(out, "rb");
    if (f == NULL)
        return 0;
    fclose(f);
    return 1;
}

static int srui_title_override(void)
{
    char           path[512];
    int            w = 0, h = 0, comp = 0;
    unsigned char* rgba = NULL;
    unsigned char* buf;
    FILE*          f;
    long           size;

    if (!SrUiGl_TitleOverridePath(path, sizeof(path)))
        return 0;
    f = fopen(path, "rb");
    if (f == NULL)
        return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (size > 0) ? (unsigned char*)malloc((size_t)size) : NULL;
    if (buf != NULL && fread(buf, 1, (size_t)size, f) == (size_t)size)
        rgba = stbi_load_from_memory(buf, (int)size, &w, &h, &comp, 4);
    free(buf);
    fclose(f);
    if (rgba == NULL || w <= 0 || h <= 0)
    {
        SH_DBG("[SR] ui: %s is not a readable PNG - using TITLE.PIX", path);
        if (rgba != NULL)
            stbi_image_free(rgba);
        return 0;
    }
    s_tex[SRT_TITLE].id = SrUiGl_Upload(rgba, w, h);
    s_tex[SRT_TITLE].w  = w;
    s_tex[SRT_TITLE].h  = h;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    stbi_image_free(rgba);
    SH_DBG("[SR] ui: title background from %s (%dx%d)", path, w, h);
    return 1;
}

const SrUiTex* SrUiGl_Tex(int which)
{
    SrImage img;
    int     ok = 0, count = 0;

    if (which < 0 || which >= SRT_COUNT)
        return NULL;
    if (s_tex[which].id)
        return &s_tex[which];
    if (s_texTried[which] || !s_inFrame)
        return NULL;
    s_texTried[which] = 1;
    if (which == SRT_TITLE && srui_title_override())
        return &s_tex[which];

    memset(&img, 0, sizeof(img));
    switch (kTexDesc[which].kind)
    {
        case SRUI_KIND_TIM:
            ok = SrData_LoadTim(kTexDesc[which].rel, kTexDesc[which].clutRow, &img);
            break;
        case SRUI_KIND_PIX16:
            ok = SrData_LoadPix16(kTexDesc[which].rel, 320, 240, &img);
            break;
        case SRUI_KIND_ICONS:
            ok = SrData_LoadIconSheet(kTexDesc[which].rel, "Data/STATUS.TIM", kTexDesc[which].clutRow, &img, &count);
            break;
    }
    if (!ok || !img.rgba || img.w <= 0 || img.h <= 0)
    {
        SH_DBG("[SR] ui: cannot load %s - those UI parts stay blank", kTexDesc[which].rel);
        SrData_FreeImage(&img);
        return NULL;
    }

    s_tex[which].id = SrUiGl_Upload(img.rgba, img.w, img.h);
    s_tex[which].w  = img.w;
    s_tex[which].h  = img.h;
    if (which == SRT_ICON_ALL) s_iconCount[0] = count;
    if (which == SRT_ICON_MIX) s_iconCount[1] = count;
    if (g_SrCfgDebug)
        SH_DBG("[SR] ui: %s %dx%d -> tex %u", kTexDesc[which].rel, img.w, img.h, s_tex[which].id);
    SrData_FreeImage(&img);
    return &s_tex[which];
}

int SrUiGl_IconCount(int sheet)
{
    if (sheet < 0 || sheet > 1)
        return 0;
    return s_iconCount[sheet];
}
