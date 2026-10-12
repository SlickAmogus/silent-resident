/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sr_ui_viewer.c - the RE1 item viewer (FUN_0044e1b0 0x0044e1b0, model loader
 * 0x004841f0 / 0x00484420): Item_m2/I##V.IVM rendered into the status
 * screen's 160x120 window at (32,16).
 *
 * The model is drawn offscreen into the overlay's own FBO (RGBA8 + depth
 * renderbuffer) with its own LEGACY-GLSL program and a float CPU transform,
 * then composited through the 2D batch. Nothing here touches PSX VRAM, the
 * OT or PsyCross's GTE, so it survives freeze-frames and native mode alike
 * (recon_sh_render 10). Camera per recon_re1_gameplay 10 and Resident-Duke
 * tools/convert_item_views.py: focal 192, window centre (112,76), distance
 * 15000 - zoom with zoom = -0xaf00 + step*0x322, intro pose
 * RotMatrix({0, step*0xC0, step*0x80}) (identity at step 64), light
 * 255 - (64-step)*4. If the IVM is missing the 40x30 icon is shown 3x.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>
#include <PsyX/common/glad.h>
#include <PsyX/PsyX_backend.h>

#include "sr.h"
#include "sr_ui_internal.h"
#include "sh_log.h"

#define VIEW_X      32
#define VIEW_Y      16
#define VIEW_W      160
#define VIEW_H      120
#define VIEW_FOCAL  192.0f
#define VIEW_NEAR   64.0f
#define VIEW_FAR    131072.0f
#define VTX_FLOATS  10 /* x y z  u v  r g b a  texw */

/* Loaded model (render thread only). */
static SrIvm  s_ivm;
static int    s_ivmOk;
static char   s_ivmPath[64];
static char   s_failPath[64];
static GLuint s_ivmTex;
static int    s_ivmTexW, s_ivmTexH;

/* GL objects. */
static GLuint s_prog, s_vao, s_vbo;
static GLint  s_locProj;
static int    s_glReady; /* 0 untried, 1 ok, -1 failed */
static GLuint s_fbo, s_fboColor, s_fboDepth;
static int    s_fboW, s_fboH, s_fboBad;

static float* s_verts;
static size_t s_vertCap; /* floats */

/* RE1 PC trig table (FUN_00440a30): Q14, clamped to +-16383. */
static int16_t s_sin[4096], s_cos[4096];
static int     s_trigReady;

/* ------------------------------------------------------------------ */
/* Math: exact GteRotationMatrixCalc (0x004406a0) as re1_model_math.py */
/* ------------------------------------------------------------------ */

static void trig_init(void)
{
    int i;
    for (i = 0; i < 4096; i++)
    {
        double a = (double)i * 0.0015339807880859375; /* 2*pi/4096 as the exe stores it */
        int    s = (int)(sin(a) * 16384.0), c = (int)(cos(a) * 16384.0);
        s_sin[i] = (int16_t)(s > 16383 ? 16383 : s < -16383 ? -16383 : s);
        s_cos[i] = (int16_t)(c > 16383 ? 16383 : c < -16383 ? -16383 : c);
    }
    s_trigReady = 1;
}

static int qmul(int a, int b)
{
    return (int)(((int64_t)a * b) / 16384);
}

/* Q12 rotation for angles (x,y,z); then the PC renderer's ApplyMatrixSV
 * convention D*R*D (D = diag(1,-1,1)) is folded in, so out = M * v / 4096. */
static void rotation(int ax, int ay, int az, int m[3][3])
{
    int x = (-ax) & 4095, y = ay & 4095, z = (-az) & 4095;
    int sx = s_sin[x], sy = s_sin[y], sz = s_sin[z];
    int cx = s_cos[x], cy = s_cos[y], cz = s_cos[z];
    int r[9], i, j;
    static const int d[3] = { 1, -1, 1 };

    r[0] = qmul(cz, cy);
    r[1] = -qmul(cy, sz);
    r[2] = sy;
    r[3] = qmul(qmul(sx, sy), cz) + qmul(cx, sz);
    r[4] = qmul(cx, cz) - qmul(qmul(sx, sz), sy);
    r[5] = -qmul(sx, cy);
    r[6] = qmul(sx, sz) - qmul(qmul(cx, sy), cz);
    r[7] = qmul(qmul(sz, sy), cx) + qmul(sx, cz);
    r[8] = qmul(cx, cy);
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            m[i][j] = d[i] * (r[i * 3 + j] / 4) * d[j];
}

/* ------------------------------------------------------------------ */
/* GL setup                                                            */
/* ------------------------------------------------------------------ */

static GLuint make_shader(GLenum type, const char* src)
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
        SH_DBG("[SR] viewer shader failed: %s", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static void viewer_gl_init(void)
{
    static const char* vs_src =
        "attribute vec3 a_pos;\n"
        "attribute vec2 a_uv;\n"
        "attribute vec4 a_col;\n"
        "attribute float a_texw;\n"
        "uniform mat4 u_proj;\n"
        "varying vec2 v_uv;\n"
        "varying vec4 v_col;\n"
        "varying float v_texw;\n"
        "void main() { v_uv = a_uv; v_col = a_col; v_texw = a_texw; gl_Position = u_proj * vec4(a_pos, 1.0); }\n";
    static const char* fs_src =
        "#ifdef GL_ES\n"
        "precision mediump float;\n"
        "#endif\n"
        "varying vec2 v_uv;\n"
        "varying vec4 v_col;\n"
        "varying float v_texw;\n"
        "uniform sampler2D u_tex;\n"
        "void main() {\n"
        "  vec4 t = texture2D(u_tex, v_uv);\n"
        "  if (v_texw > 0.5 && t.a < 0.5) discard;\n" /* PSX colour 0x0000 = transparent texel */
        "  gl_FragColor = mix(vec4(1.0), t, v_texw) * v_col;\n"
        "}\n";
    GLuint vs, fs;
    GLint  ok = 0, prevProg = 0, prevVao = 0, prevBuf = 0;

    s_glReady = -1;
    vs = make_shader(GL_VERTEX_SHADER, vs_src);
    fs = make_shader(GL_FRAGMENT_SHADER, fs_src);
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
    glBindAttribLocation(s_prog, 3, "a_texw");
    glLinkProgram(s_prog);
    glGetProgramiv(s_prog, GL_LINK_STATUS, &ok);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!ok)
    {
        char log[512];
        glGetProgramInfoLog(s_prog, (GLsizei)sizeof(log), NULL, log);
        SH_DBG("[SR] viewer link failed: %s", log);
        glDeleteProgram(s_prog);
        s_prog = 0;
        return;
    }
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glUseProgram(s_prog);
    glUniform1i(glGetUniformLocation(s_prog, "u_tex"), 0);
    s_locProj = glGetUniformLocation(s_prog, "u_proj");
    glUseProgram((GLuint)prevProg);

    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);
    glGenVertexArrays(1, &s_vao);
    glGenBuffers(1, &s_vbo);
    glBindVertexArray((GLuint)prevVao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prevBuf);
    s_glReady = 1;
}

/* Sized to the overlay scale so the model is as crisp as the 2D art. */
static int viewer_fbo(void)
{
    int k = (int)ceilf(g_SrUiMap.s), w, h;
    GLint prevRb = 0, prevTex = 0, prevDraw = 0, prevRead = 0;
    GLenum st;

    if (s_fboBad)
        return 0;
    if (k < 1) k = 1;
    if (k > 8) k = 8;
    w = VIEW_W * k;
    h = VIEW_H * k;
    if (s_fbo && w == s_fboW && h == s_fboH)
        return 1;

    glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRb);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);

    if (!s_fbo)
    {
        glGenFramebuffers(1, &s_fbo);
        glGenTextures(1, &s_fboColor);
        glGenRenderbuffers(1, &s_fboDepth);
    }
    glBindTexture(GL_TEXTURE_2D, s_fboColor);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindRenderbuffer(GL_RENDERBUFFER, s_fboDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s_fboColor, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, s_fboDepth);
    st = glCheckFramebufferStatus(GL_FRAMEBUFFER);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevRead);
    glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)prevRb);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);

    if (st != GL_FRAMEBUFFER_COMPLETE)
    {
        SH_DBG("[SR] viewer FBO incomplete (0x%x) - icon fallback", (unsigned)st);
        s_fboBad = 1;
        return 0;
    }
    s_fboW = w;
    s_fboH = h;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Model                                                               */
/* ------------------------------------------------------------------ */

static void ivm_release(void)
{
    if (s_ivmOk)
        SrData_FreeIvm(&s_ivm);
    memset(&s_ivm, 0, sizeof(s_ivm));
    s_ivmOk = 0;
    if (s_ivmTex)
        SrUiGl_Retire(s_ivmTex);
    s_ivmTex     = 0;
    s_ivmPath[0] = 0;
}

/* Loads the IVM for the viewer slot (render thread, once per item). */
static int ivm_select(const char* rel)
{
    if (!rel || !rel[0])
    {
        ivm_release();
        return 0;
    }
    if (s_ivmOk && strcmp(rel, s_ivmPath) == 0)
        return 1;
    if (strcmp(rel, s_failPath) == 0)
        return 0;

    ivm_release();
    if (!SrData_LoadIvm(rel, &s_ivm) || !s_ivm.tex.rgba || s_ivm.meshCount <= 0)
    {
        SH_DBG("[SR] viewer: %s unavailable - showing the icon", rel);
        SrData_FreeIvm(&s_ivm);
        memset(&s_ivm, 0, sizeof(s_ivm));
        strncpy(s_failPath, rel, sizeof(s_failPath) - 1);
        s_failPath[sizeof(s_failPath) - 1] = 0;
        return 0;
    }
    s_ivmOk = 1;
    strncpy(s_ivmPath, rel, sizeof(s_ivmPath) - 1);
    s_ivmPath[sizeof(s_ivmPath) - 1] = 0;
    s_ivmTexW = s_ivm.tex.w;
    s_ivmTexH = s_ivm.tex.h;
    s_ivmTex  = SrUiGl_Upload(s_ivm.tex.rgba, s_ivm.tex.w, s_ivm.tex.h);
    if (g_SrCfgDebug)
        SH_DBG("[SR] viewer: %s meshes=%d tex %dx%d", rel, s_ivm.meshCount, s_ivm.tex.w, s_ivm.tex.h);
    return 1;
}

/* Builds camera-space triangles for this step. pass 0 = opaque, 1 = ABE. */
static int build_verts(int pass, int step, float light)
{
    int    m[3][3], mi, ti, k, n = 0;
    float  dist = 15000.0f - (float)(-0xaf00 + step * 0x322);
    size_t need = 0;

    for (mi = 0; mi < s_ivm.meshCount && mi < 2; mi++)
        need += (size_t)s_ivm.mesh[mi].nTri * 3 * VTX_FLOATS;
    if (need > s_vertCap)
    {
        float* nv = (float*)realloc(s_verts, need * sizeof(float));
        if (!nv)
            return 0;
        s_verts   = nv;
        s_vertCap = need;
    }

    rotation(0, step * 0xC0, step * 0x80, m);
    for (mi = 0; mi < s_ivm.meshCount && mi < 2; mi++)
    {
        const SrMesh* me = &s_ivm.mesh[mi];
        if (!me->verts || !me->tris)
            continue;
        for (ti = 0; ti < me->nTri; ti++)
        {
            const SrTri* t = &me->tris[ti];
            int textured = (t->mode & 0x04) != 0; /* TMD TME bit */
            int semi     = (t->mode & 0x02) != 0; /* TMD ABE bit */
            if (semi != pass)
                continue;
            if (t->v[0] >= me->nVert || t->v[1] >= me->nVert || t->v[2] >= me->nVert)
                continue;
            for (k = 0; k < 3; k++)
            {
                const SrVec4s* p = &me->verts[t->v[k]];
                float* o = &s_verts[n * VTX_FLOATS];
                float  rx = (float)(m[0][0] * p->x + m[0][1] * p->y + m[0][2] * p->z) / 4096.0f;
                float  ry = (float)(m[1][0] * p->x + m[1][1] * p->y + m[1][2] * p->z) / 4096.0f;
                float  rz = (float)(m[2][0] * p->x + m[2][1] * p->y + m[2][2] * p->z) / 4096.0f;
                /* convert_item_views basis C = (-x,-z,-y) seen from a camera
                 * looking down +X: screen right = z, screen down = y, depth = dist - x. */
                o[0] = rz;
                o[1] = ry;
                o[2] = dist - rx;
                if (textured && s_ivmTexW > 0 && s_ivmTexH > 0)
                {
                    /* 8bpp: one texture page = 64 halfwords = 128 texels. */
                    int tx = (t->uv[k][0] + 128 * (t->tpage & 0xF)) % s_ivmTexW;
                    int ty = (t->uv[k][1] + 256 * ((t->tpage >> 4) & 1)) % s_ivmTexH;
                    o[3] = ((float)tx + 0.5f) / (float)s_ivmTexW;
                    o[4] = ((float)ty + 0.5f) / (float)s_ivmTexH;
                    o[5] = o[6] = o[7] = light;
                    o[9] = 1.0f;
                }
                else
                {
                    o[3] = o[4] = 0.0f;
                    o[5] = light * t->rgb[0] / 255.0f;
                    o[6] = light * t->rgb[1] / 255.0f;
                    o[7] = light * t->rgb[2] / 255.0f;
                    o[9] = 0.0f;
                }
                /* PSX ABE mode 0 averages with the background. */
                o[8] = semi ? 0.5f : 1.0f;
                n++;
            }
        }
    }
    return n;
}

static void draw_pass(int verts)
{
    if (verts <= 0)
        return;
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)verts * VTX_FLOATS * sizeof(float)), s_verts, GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, verts);
}

/* Renders the model into the FBO. Returns 1 if the FBO holds a fresh image. */
static int render_model(int step, float light)
{
    GLint     prevDraw = 0, prevRead = 0, prevVp[4], prevDepthFunc = GL_LESS, prevRb = 0;
    GLboolean prevDepthMask = GL_TRUE, prevColorMask[4];
    GLfloat   prevClear[4], prevClearDepth = 1.0f;
    float     proj[16];
    int       n;

    if (s_glReady == 0)
        viewer_gl_init();
    if (s_glReady != 1 || !viewer_fbo())
        return 0;

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    glGetIntegerv(GL_VIEWPORT, prevVp);
    glGetIntegerv(GL_DEPTH_FUNC, &prevDepthFunc);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &prevRb);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    glGetBooleanv(GL_COLOR_WRITEMASK, prevColorMask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClear);
    glGetFloatv(GL_DEPTH_CLEAR_VALUE, &prevClearDepth);

    glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
    glViewport(0, 0, s_fboW, s_fboH);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    /* glClearDepth is desktop-only, glClearDepthf GLES/4.1: use what loaded. */
    if (glad_glClearDepth)
        glClearDepth(1.0);
    else if (glad_glClearDepthf)
        glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    memset(proj, 0, sizeof(proj));
    proj[0]  = VIEW_FOCAL / (VIEW_W * 0.5f);
    proj[5]  = -VIEW_FOCAL / (VIEW_H * 0.5f); /* RE screen y grows downward */
    proj[10] = (VIEW_FAR + VIEW_NEAR) / (VIEW_FAR - VIEW_NEAR);
    proj[11] = 1.0f;
    proj[14] = -2.0f * VIEW_FAR * VIEW_NEAR / (VIEW_FAR - VIEW_NEAR);

    glUseProgram(s_prog);
    glUniformMatrix4fv(s_locProj, 1, GL_FALSE, proj);
    glBindVertexArray(s_vao);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, VTX_FLOATS * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, VTX_FLOATS * sizeof(float), (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, VTX_FLOATS * sizeof(float), (void*)(5 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, VTX_FLOATS * sizeof(float), (void*)(9 * sizeof(float)));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, s_ivmTex);

    /* TMD prims are single-sided but Duke had to double-side the IVMs, so no
     * culling here either. */
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_BLEND);
    n = build_verts(0, step, light);
    draw_pass(n);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);
    glDepthMask(GL_FALSE);
    n = build_verts(1, step, light);
    draw_pass(n);

    /* Restore everything SrUiGl_Begin did not already save. */
    glDisable(GL_DEPTH_TEST);
    glDepthMask(prevDepthMask);
    glDepthFunc((GLenum)prevDepthFunc);
    glColorMask(prevColorMask[0], prevColorMask[1], prevColorMask[2], prevColorMask[3]);
    glClearColor(prevClear[0], prevClear[1], prevClear[2], prevClear[3]);
    if (glad_glClearDepth)
        glClearDepth((double)prevClearDepth);
    else if (glad_glClearDepthf)
        glClearDepthf(prevClearDepth);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevRead);
    glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)prevRb);
    glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Entry                                                               */
/* ------------------------------------------------------------------ */

static void draw_icon_fallback(const SrSlot* s, float light)
{
    int sheet = 0, row, count;
    const SrUiTex* icons;

    if (!s || !s->reId)
        return;
    row   = SrItems_SlotIcon(s, &sheet);
    icons = SrUiGl_Tex(sheet ? SRT_ICON_MIX : SRT_ICON_ALL);
    count = SrUiGl_IconCount(sheet ? 1 : 0);
    if (!icons || row < 0 || (count > 0 && row >= count) || (row + 1) * 30 > icons->h)
        return;
    SrUiGl_Blit(icons, 0, row * 30, 40, 30, (float)(VIEW_X + (VIEW_W - 120) / 2), (float)(VIEW_Y + (VIEW_H - 90) / 2),
                120.0f, 90.0f, 0, light, light, light, 1.0f);
}

void SrUiViewer_Draw(void)
{
    const SrMenu* m = &g_SrMenu;
    int   step = m->viewerStep > 64 ? 64 : m->viewerStep;
    int   li   = 255 - (64 - step) * 4;
    float light;

    if (!Sr_Active() || m->viewerMode == 0)
        return;
    if (li < 0) li = 0;
    light = (float)li / 255.0f;

    if (!s_trigReady)
        trig_init();

    if (ivm_select(SrItems_IvmFile(&m->viewerSlot)))
    {
        int ok;
        SrUiGl_Flush();
        ok = render_model(step, light);
        SrUiGl_Rebind();
        if (ok)
        {
            SrUiTex fb;
            fb.id = s_fboColor;
            fb.w  = s_fboW;
            fb.h  = s_fboH;
            /* GL textures are bottom-up; the batch maps v=0 to the top. */
            SrUiGl_Blit(&fb, 0, 0, s_fboW, s_fboH, (float)VIEW_X, (float)VIEW_Y, (float)VIEW_W, (float)VIEW_H,
                        SRUI_FLIPV, 1.0f, 1.0f, 1.0f, 1.0f);
            return;
        }
    }
    draw_icon_fallback(&m->viewerSlot, light);
}
