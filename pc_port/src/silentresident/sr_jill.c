/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident, module jill: Jill's draw meshes, skin texture and the
 * muzzle/world-position query.
 *
 * CHAR11's TMD objects are copied into SH bone-local Q8 units once (render
 * recon 4: scale lives in the vertices, never in a matrix that reaches the
 * light setup). The 8bpp skin is two independent 128x256 sheets, each with its
 * own palette (formats 4.2), so it becomes two rows of the virtual hires pool
 * slot SR_JILL_POOL_SLOT and costs no PSX VRAM (render recon 6: SH has no free
 * 128x256-word block). */

#include "game.h"

#include <stdlib.h>
#include <string.h>

#include "hires_override.h"
#include "sh_log.h"
#include "silentresident/sr.h"
#include "silentresident/sr_jill_internal.h"

#define SR_HAND_CACHE 16 /* weapon path table ids 0..13 (formats 6) */
#define SR_SKIN_HALF_W 128

SrDrawMesh g_SrJillBody[SR_JOINTS];
int        g_SrJillReady;

typedef struct
{
    SrDrawMesh    mesh;
    const SrMesh* src;   /* EMW mesh it was built from; a reload rebuilds */
    int           built;
} SrHandSlot;

static SrHandSlot s_hand[SR_HAND_CACHE];
static int        s_builtPct;
static uint8_t*   s_skin[2];   /* RGBA 128 x s_skinH, kept to re-register after a pool reset */
static int        s_skinH;
static int        s_texLive;
static int        s_texRetry;
static int        s_slotReset;

uint16_t SrJill_ClutWord(int row)
{
    /* hires_override.h canonical encoding: slot id in clut X bits, row in the
     * 16-row Y group, bit 15 marks the word virtual. */
    return (uint16_t)(((HIRES_POOL_CLUT_ROW_BASE + (SR_JILL_POOL_SLOT / 64) * HIRES_POOL_MAX_ROWS + row) << 6) |
                      (SR_JILL_POOL_SLOT % 64));
}

static void mesh_free(SrDrawMesh* m)
{
    free(m->verts);
    free(m->norms);
    free(m->tris);
    memset(m, 0, sizeof(*m));
}

static int mesh_build(const SrMesh* src, SrDrawMesh* dst)
{
    static int s_warnUntextured = 0;
    int        i, k, n;

    mesh_free(dst);
    if (src == NULL || src->nVert == 0 || src->nTri == 0 || src->verts == NULL || src->tris == NULL)
    {
        return 0;
    }

    dst->verts = (SVECTOR*)calloc(src->nVert, sizeof(SVECTOR));
    dst->norms = (SVECTOR*)calloc(src->nNorm > 0 ? src->nNorm : 1, sizeof(SVECTOR));
    dst->tris  = (SrDrawTri*)calloc(src->nTri, sizeof(SrDrawTri));
    if (dst->verts == NULL || dst->norms == NULL || dst->tris == NULL)
    {
        mesh_free(dst);
        return 0;
    }

    for (i = 0; i < src->nVert; i++)
    {
        dst->verts[i].vx = (short)SrJill_ReToQ8(src->verts[i].x);
        dst->verts[i].vy = (short)SrJill_ReToQ8(src->verts[i].y);
        dst->verts[i].vz = (short)SrJill_ReToQ8(src->verts[i].z);
    }
    /* RE normals are already Q12 unit vectors; SH's s8 normals are what the
     * stock shade path shifts by 5. */
    for (i = 0; i < src->nNorm && src->norms != NULL; i++)
    {
        dst->norms[i].vx = src->norms[i].x;
        dst->norms[i].vy = src->norms[i].y;
        dst->norms[i].vz = src->norms[i].z;
    }
    dst->nVert = src->nVert;
    dst->nNorm = (src->norms != NULL) ? src->nNorm : 0;

    n = 0;
    for (i = 0; i < src->nTri; i++)
    {
        const SrTri* t = &src->tris[i];
        SrDrawTri*   d = &dst->tris[n];
        int          row, ok = 1;

        /* G3 carries no texture and the emit is the textured GT3 clone; no
         * Jill or EMW prim uses it (formats 3.3). */
        if (t->mode == 0x30)
        {
            if (!s_warnUntextured)
            {
                s_warnUntextured = 1;
                SH_DBG("[SR] Jill mesh: untextured G3 prim skipped");
            }
            continue;
        }
        for (k = 0; k < 3; k++)
        {
            if (t->v[k] >= src->nVert || t->n[k] >= dst->nNorm)
            {
                ok = 0;
            }
        }
        if (!ok)
        {
            continue;
        }

        for (k = 0; k < 3; k++)
        {
            d->v[k]  = t->v[k];
            d->n[k]  = t->n[k];
            d->uv[k] = (uint16_t)(t->uv[k][0] | (t->uv[k][1] << 8));
        }
        /* Row = which of the two palettes; in the pool each palette owns its
         * half of the atlas, so the page-x bit is dropped and u stays 0..127. */
        row = (int)((t->clut >> 6) & 0x1FF) - 480;
        if (row < 0 || row > 1)
        {
            row = 0;
        }
        d->clut  = SrJill_ClutWord(row);
        d->flags = (uint16_t)((t->tpage & 0x60) | 0x80);
        if (t->mode == 0x36)
        {
            d->flags |= 0x8000;
        }
        n++;
    }
    dst->nTri = (uint16_t)n;
    return n > 0;
}

static void hand_cache_clear(void)
{
    int i;

    for (i = 0; i < SR_HAND_CACHE; i++)
    {
        mesh_free(&s_hand[i].mesh);
        s_hand[i].src   = NULL;
        s_hand[i].built = 0;
    }
}

static int body_build(void)
{
    int j, tris = 0;

    for (j = 0; j < SR_JOINTS; j++)
    {
        if (j < g_SrJillEmd.meshCount)
        {
            mesh_build(&g_SrJillEmd.mesh[j], &g_SrJillBody[j]);
        }
        else
        {
            mesh_free(&g_SrJillBody[j]);
        }
        tris += g_SrJillBody[j].nTri;
    }
    s_builtPct = g_SrCfgScalePct;
    return tris;
}

const SrDrawMesh* SrJill_HandMesh(int reWeaponId)
{
    const SrEmw* w;
    SrHandSlot*  h;

    if (reWeaponId <= SR_WPN_NONE || reWeaponId >= SR_HAND_CACHE)
    {
        return &g_SrJillBody[14];
    }
    w = SrData_Weapon(reWeaponId);
    if (w == NULL || w->hand.nTri == 0)
    {
        return &g_SrJillBody[14];
    }

    h = &s_hand[reWeaponId];
    if (!h->built || h->src != &w->hand)
    {
        h->built = 1;
        h->src   = &w->hand;
        if (!mesh_build(&w->hand, &h->mesh))
        {
            SH_DBG("[SR] weapon %d hand mesh unusable; drawing the bare hand", reWeaponId);
        }
    }
    return (h->mesh.nTri > 0) ? &h->mesh : &g_SrJillBody[14];
}

void SrJill_RefreshScale(void)
{
    if (!g_SrJillReady || s_builtPct == g_SrCfgScalePct)
    {
        return;
    }
    SH_DBG("[SR] Jill scale %d%% -> %d%%: rebuilding meshes", s_builtPct, g_SrCfgScalePct);
    body_build();
    hand_cache_clear();
}

static int skin_decode(void)
{
    SrImage img[2];
    int     row, y;

    memset(img, 0, sizeof(img));
    for (row = 0; row < 2; row++)
    {
        free(s_skin[row]);
        s_skin[row] = NULL;
    }
    if (g_SrJillEmd.tim == NULL || g_SrJillEmd.timSize == 0)
    {
        return 0;
    }

    for (row = 0; row < 2; row++)
    {
        if (!SrData_DecodeTim(g_SrJillEmd.tim, g_SrJillEmd.timSize, row, &img[row]) || img[row].rgba == NULL ||
            img[row].w < 2 * SR_SKIN_HALF_W || img[row].h <= 0)
        {
            SH_DBG("[SR] CHAR11 skin decode failed (clut row %d)", row);
            SrData_FreeImage(&img[0]);
            SrData_FreeImage(&img[1]);
            return 0;
        }
    }
    if (img[0].h != img[1].h)
    {
        SrData_FreeImage(&img[0]);
        SrData_FreeImage(&img[1]);
        return 0;
    }

    s_skinH = img[0].h;
    for (row = 0; row < 2; row++)
    {
        /* tsb page 0 prims sample palette 0 from the left 128 texels, page 1
         * prims palette 1 from the right 128 (formats 4.2). */
        int x0 = row * SR_SKIN_HALF_W;

        s_skin[row] = (uint8_t*)malloc((size_t)SR_SKIN_HALF_W * s_skinH * 4);
        if (s_skin[row] == NULL)
        {
            SrData_FreeImage(&img[0]);
            SrData_FreeImage(&img[1]);
            return 0;
        }
        for (y = 0; y < s_skinH; y++)
        {
            memcpy(s_skin[row] + (size_t)y * SR_SKIN_HALF_W * 4,
                   img[row].rgba + ((size_t)y * img[row].w + x0) * 4, (size_t)SR_SKIN_HALF_W * 4);
        }
    }
    SrData_FreeImage(&img[0]);
    SrData_FreeImage(&img[1]);
    return 1;
}

int SrJill_EnsureTexture(void)
{
    int row;

    if (!g_SrJillReady || s_skin[0] == NULL || s_skin[1] == NULL)
    {
        return 0;
    }

    /* The pool row can vanish under us (slot reset, budget eviction), and
     * PsyCross then drops every Jill prim ([CLUTDROP]). Row 1 falls back to
     * row 0 in the lookup, so row 0 is the observable one; both rows are
     * always registered and reset together. */
    if (s_texLive && HiresOverride_LookupByTpageClut(0x80, SrJill_ClutWord(0), NULL, NULL, NULL, NULL, NULL, NULL) != 0)
    {
        return 1;
    }
    if (s_texLive)
    {
        SH_DBG("[SR] Jill skin left pool slot %d; re-registering", SR_JILL_POOL_SLOT);
        s_texLive  = 0;
        s_texRetry = 0;
    }
    /* A failing GL upload is not retried every frame. */
    if (s_texRetry > 0)
    {
        s_texRetry--;
        return 0;
    }

    /* Persists across map loads (PoolSlotsReset frees only < 256); the reset
     * drops anything a previous session or a stale registration left. */
    if (!s_slotReset)
    {
        HiresOverride_CharaPoolSlotReset(SR_JILL_POOL_SLOT);
        s_slotReset = 1;
    }
    for (row = 0; row < 2; row++)
    {
        if (HiresOverride_PoolSlotRegisterRGBA(SR_JILL_POOL_SLOT, row, s_skin[row], SR_SKIN_HALF_W, s_skinH,
                                               SR_SKIN_HALF_W, s_skinH) != 0)
        {
            SH_DBG("[SR] Jill skin row %d upload to pool slot %d failed", row, SR_JILL_POOL_SLOT);
            s_texRetry = 120;
            return 0;
        }
    }
    s_texLive = 1;
    SH_DBG("[SR] Jill skin registered: pool slot %d rows 0/1 (clut 0x%04X/0x%04X) %dx%d", SR_JILL_POOL_SLOT,
           (unsigned)SrJill_ClutWord(0), (unsigned)SrJill_ClutWord(1), SR_SKIN_HALF_W, s_skinH);
    return 1;
}

int SrJill_Init(void)
{
    int tris, id, hands = 0;

    g_SrJillReady = 0;
    s_texLive     = 0;
    s_texRetry    = 0;
    s_slotReset   = 0;
    hand_cache_clear();

    if (g_SrJillEmd.file == NULL || g_SrJillEmd.meshCount < SR_JOINTS)
    {
        SH_DBG("[SR] SrJill_Init: CHAR11 not loaded (meshes %d)", g_SrJillEmd.meshCount);
        return 0;
    }

    tris = body_build();
    if (tris == 0)
    {
        SH_DBG("[SR] SrJill_Init: CHAR11 has no drawable triangles");
        return 0;
    }
    if (!skin_decode())
    {
        SH_DBG("[SR] SrJill_Init: CHAR11 skin missing or not 8bpp 256 wide");
        return 0;
    }

    g_SrJillReady = 1;
    SrAnim_Reset(&g_SrJillAnim);
    /* Build the armed hands now so equipping never allocates mid-frame. */
    for (id = SR_WPN_BERETTA; id <= SR_WPN_SHOTGUN; id++)
    {
        if (SrJill_HandMesh(id) != &g_SrJillBody[14])
        {
            hands++;
        }
    }
    SH_DBG("[SR] Jill ready: %d tris in %d joints, %d armed hands, scale %d%% (%d RE/m)", tris, SR_JOINTS, hands,
           g_SrCfgScalePct, SR_RE_UNITS_PER_M);
    return 1;
}

static int32_t re_to_q12(int32_t re)
{
    return Sr_ReToQ12(re);
}

void SrJill_JointWorldPos(int joint, const int16_t localRe[3], int32_t outQ12[3])
{
    s_SubCharacter* player = &g_SysWork.playerWork.player;
    MATRIX          w[SR_JOINTS];
    int32_t         rootT[3];
    int32_t         local[3];
    int             k;

    rootT[0] = player->position.vx;
    rootT[1] = player->position.vy;
    rootT[2] = player->position.vz;
    if (!Sr_Active() || !g_SrJillReady || joint < 0 || joint >= SR_JOINTS)
    {
        for (k = 0; k < 3; k++)
        {
            outQ12[k] = rootT[k];
        }
        return;
    }

    SrJill_EvalRig(&g_SrJillAnim, &g_SrJillEmd, Sr_ReYawFromSh(player->rotation.vy), rootT, re_to_q12, w);
    for (k = 0; k < 3; k++)
    {
        local[k] = Sr_ReToQ12(localRe != NULL ? localRe[k] : 0);
    }
    SrJill_MatApply(&w[joint], local, outQ12);
}
