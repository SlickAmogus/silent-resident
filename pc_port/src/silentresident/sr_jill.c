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
static SrSkin     s_jillSkin = { SR_JILL_POOL_SLOT, "Jill" };

uint16_t SrRig_ClutWord(int slot, int row)
{
    /* hires_override.h canonical encoding: slot id in clut X bits, row in the
     * 16-row Y group, bit 15 marks the word virtual. */
    return (uint16_t)(((HIRES_POOL_CLUT_ROW_BASE + (slot / 64) * HIRES_POOL_MAX_ROWS + row) << 6) | (slot % 64));
}

uint16_t SrJill_ClutWord(int row)
{
    return SrRig_ClutWord(SR_JILL_POOL_SLOT, row);
}

void SrRig_MeshFree(SrDrawMesh* m)
{
    free(m->verts);
    free(m->norms);
    free(m->tris);
    memset(m, 0, sizeof(*m));
}

static void mesh_free(SrDrawMesh* m)
{
    SrRig_MeshFree(m);
}

static int mesh_build(const SrMesh* src, SrDrawMesh* dst)
{
    return SrRig_MeshBuild(src, dst, SR_JILL_POOL_SLOT);
}

int SrRig_MeshBuild(const SrMesh* src, SrDrawMesh* dst, int slot)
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
        d->clut  = SrRig_ClutWord(slot, row);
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

int SrSkin_Decode(SrSkin* sk, const SrEmd* emd)
{
    SrImage img[2];
    int     row, y;

    memset(img, 0, sizeof(img));
    for (row = 0; row < 2; row++)
    {
        free(sk->rows[row]);
        sk->rows[row] = NULL;
    }
    sk->live  = 0;
    sk->retry = 0;
    if (emd == NULL || emd->tim == NULL || emd->timSize == 0)
    {
        return 0;
    }

    for (row = 0; row < 2; row++)
    {
        if (!SrData_DecodeTim(emd->tim, emd->timSize, row, &img[row]) || img[row].rgba == NULL ||
            img[row].w < 2 * SR_SKIN_HALF_W || img[row].h <= 0)
        {
            SrData_FreeImage(&img[row]);
            /* EM1101 has a single palette and only page-0 prims: row 1 is
             * never sampled, so it may borrow row 0's decode. */
            if (row == 1 && img[0].rgba != NULL)
            {
                continue;
            }
            SH_DBG("[SR] %s skin decode failed (clut row %d)", sk->name, row);
            SrData_FreeImage(&img[0]);
            return 0;
        }
    }
    if (img[1].rgba != NULL && img[0].h != img[1].h)
    {
        SrData_FreeImage(&img[0]);
        SrData_FreeImage(&img[1]);
        return 0;
    }

    sk->h = img[0].h;
    for (row = 0; row < 2; row++)
    {
        /* tsb page 0 prims sample palette 0 from the left 128 texels, page 1
         * prims palette 1 from the right 128 (formats 4.2). */
        const SrImage* src = (img[row].rgba != NULL) ? &img[row] : &img[0];
        int            x0  = row * SR_SKIN_HALF_W;

        sk->rows[row] = (uint8_t*)malloc((size_t)SR_SKIN_HALF_W * sk->h * 4);
        if (sk->rows[row] == NULL)
        {
            SrData_FreeImage(&img[0]);
            SrData_FreeImage(&img[1]);
            return 0;
        }
        for (y = 0; y < sk->h; y++)
        {
            memcpy(sk->rows[row] + (size_t)y * SR_SKIN_HALF_W * 4,
                   src->rgba + ((size_t)y * src->w + x0) * 4, (size_t)SR_SKIN_HALF_W * 4);
        }
    }
    SrData_FreeImage(&img[0]);
    SrData_FreeImage(&img[1]);
    return 1;
}

int SrSkin_Ensure(SrSkin* sk)
{
    int row;

    if (sk->rows[0] == NULL || sk->rows[1] == NULL)
    {
        return 0;
    }

    /* The pool row can vanish under us (slot reset, budget eviction), and
     * PsyCross then drops every prim ([CLUTDROP]). Row 1 falls back to row 0
     * in the lookup, so row 0 is the observable one; both rows are always
     * registered and reset together. */
    if (sk->live &&
        HiresOverride_LookupByTpageClut(0x80, SrRig_ClutWord(sk->slot, 0), NULL, NULL, NULL, NULL, NULL, NULL) != 0)
    {
        return 1;
    }
    if (sk->live)
    {
        SH_DBG("[SR] %s skin left pool slot %d; re-registering", sk->name, sk->slot);
        sk->live  = 0;
        sk->retry = 0;
    }
    /* A failing GL upload is not retried every frame. */
    if (sk->retry > 0)
    {
        sk->retry--;
        return 0;
    }

    /* Persists across map loads (PoolSlotsReset frees only < 256); the reset
     * drops anything a previous session or a stale registration left. */
    if (!sk->reset)
    {
        HiresOverride_CharaPoolSlotReset(sk->slot);
        sk->reset = 1;
    }
    for (row = 0; row < 2; row++)
    {
        if (HiresOverride_PoolSlotRegisterRGBA(sk->slot, row, sk->rows[row], SR_SKIN_HALF_W, sk->h, SR_SKIN_HALF_W,
                                               sk->h) != 0)
        {
            SH_DBG("[SR] %s skin row %d upload to pool slot %d failed", sk->name, row, sk->slot);
            sk->retry = 120;
            return 0;
        }
    }
    sk->live = 1;
    SH_DBG("[SR] %s skin registered: pool slot %d rows 0/1 (clut 0x%04X/0x%04X) %dx%d", sk->name, sk->slot,
           (unsigned)SrRig_ClutWord(sk->slot, 0), (unsigned)SrRig_ClutWord(sk->slot, 1), SR_SKIN_HALF_W, sk->h);
    return 1;
}

int SrJill_EnsureTexture(void)
{
    if (!g_SrJillReady)
    {
        return 0;
    }
    return SrSkin_Ensure(&s_jillSkin);
}

int SrJill_Init(void)
{
    int tris, id, hands = 0;

    g_SrJillReady     = 0;
    s_jillSkin.reset  = 0;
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
    if (!SrSkin_Decode(&s_jillSkin, &g_SrJillEmd))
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
