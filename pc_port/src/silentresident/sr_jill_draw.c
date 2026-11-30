/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident, module jill: draws Jill in Harry's place (hook H11, inside
 * func_8003DA9C instead of func_80045534).
 *
 * The rig is a private GsCOORDINATE2 chain, so SH's own hierarchy/view code
 * (Vw_CoordToWorldAndViewMatrices) produces the per-joint matrices exactly as
 * for Harry's bones, and each joint is emitted through a copy of the stock LIT
 * character chain (func_8005A21C: transform func_8005A900, shade func_8005AA08,
 * emit func_8005AC50) taken from pc_wide_lm_draw.c. Copied, not shared: that
 * file belongs to the v7 ILM path, and Jill differs in two places -- RE
 * normals are Q12 and must not be shifted, and her meshes are triangles only.
 * The caller has already set g_PsyX_NoShadowCast, g_PsyX_CharaFade and the
 * timer lighting wrap (world_draw.c:1606-1697), and Harry still animates
 * underneath, so everything that reads his bones keeps working. */

#include "game.h"
#include "inline_no_dmpsx.h"

#include <psyq/gtemac.h>

#include "bodyprog/bodyprog.h"
#include "bodyprog/math/arithmetic.h"
#include "bodyprog/math/math.h"
#include "bodyprog/gfx/world.h"
#include "bodyprog/view/vw_calc.h"

#include <stdlib.h>
#include <string.h>

extern int g_PcHideHarryFpsBody;

#include "pc_config.h"
#include "sh_log.h"
#include "silentresident/sr.h"
#include "silentresident/sr_jill_internal.h"

/* Externs exactly as pc_wide_lm_draw.c:34-47 declares them. */
extern s_WorldEnvWork g_WorldEnvWork;
extern void func_80057228(MATRIX* mat, s32 alpha, SVECTOR* arg2, VECTOR3* arg3);
extern PACKET* Pc_PacketBuf_End(void);
extern int PsyX_PGXP_TriBackface(const void* a, const void* b, const void* c, int nclip);
/* math_impl.c; the psyq libgte.h prototype is not on the PC include path. */
extern long ReadGeomScreen(void);

/* ---- Macros cloned from pc_wide_lm_draw.c (themselves func_8005AC50's
 *      file-local set in bodyprog_80055028.c). ---- */

#define SRJ_FOG_FAR_DIST() (g_PcConfig.disableCulling ? 0x7FFFFFFF : g_WorldEnvWork.fog.farDistance)
/* Fog maps cull on the NEAREST vertex so the drawn part ends beyond full fog. */
#define SRJ_FOG_CULL_DEPTH(avgz, minz) \
    ((g_WorldEnvWork.isFogEnabled && (minz) < (avgz)) ? (minz) : (avgz))

/* PsyCross does not clip huge polys; drop any vertex far off-screen. */
#define SRJ_SCREEN_BOUND 1024
#define SRJ_VERTEX_OOB(packed) \
    ((s16)((packed) & 0xFFFF) < -SRJ_SCREEN_BOUND || (s16)((packed) & 0xFFFF) > SRJ_SCREEN_BOUND || \
     (s16)(((packed) >> 16) & 0xFFFF) < -SRJ_SCREEN_BOUND || (s16)(((packed) >> 16) & 0xFFFF) > SRJ_SCREEN_BOUND)

#define SRJ_CLAMP_OT_DEPTH(depth, shift)                                        \
    do {                                                                        \
        if ((((depth) >> (shift)) >> 2) >= ORDERING_TABLE_SIZE)                 \
            (depth) = (ORDERING_TABLE_SIZE - 1) << ((shift) + 2);               \
    } while (0)

#define SRJ_WHOLEMAP_FARCAP(cap)                                                \
    do { if (Pc_WholeMapDrawActive()) (cap) = 0x7FFFFFFF; } while (0)
#define SRJ_WHOLEMAP_DEPTH_RESCUE(depth, shift)                                 \
    do {                                                                        \
        if ((depth) < 0 && Pc_WholeMapDrawActive())                            \
            (depth) = (ORDERING_TABLE_SIZE - 1) << ((shift) + 2);              \
    } while (0)

#define SRJ_SCREEN_Z_TO_FOG(z) ({ \
    s32 _z = (s32)(z); s32 _fb; \
    if (!g_WorldEnvWork.isFogEnabled) { _fb = 0; } \
    else if (_z < (1 << g_WorldEnvWork.fog.depthShift)) { \
        s32 _idx = (_z << 7) >> g_WorldEnvWork.fog.depthShift; \
        if (_idx < 0) { _idx = 0; } \
        if (_idx > 127) { _idx = 127; } \
        _fb = g_WorldEnvWork.fogRamp[_idx]; \
    } else { _fb = 255; } \
    (u8)((_fb * 127) >> 8); })

#define SRJ_STRGB3_VEC(r0) do {                      \
        *(u32*)((char*)(r0) + 0) = MFC2(20);         \
        *(u32*)((char*)(r0) + 4) = MFC2(21);         \
        *(u32*)((char*)(r0) + 8) = MFC2(22);         \
    } while (0)

#define SRJ_CLAMP_IDX(i, cnt) ((i) < (cnt) ? (i) : (cnt) - 1)

/* Private rig: [0] = entity root (player position + RE yaw), [1+j] = RE joint j. */
static GsCOORDINATE2 s_coords[1 + SR_JOINTS];

/* Scratch grown to high-water, +2 slack for the 3-at-a-time GTE batches. */
static DVECTOR* s_xy;
static s16*     s_z;
static s32*     s_shade;
static u32      s_vertCap;
static u32      s_shadeCap;

static int sr_bufs_ensure(u32 vertCount, u32 normCount)
{
    if (vertCount > s_vertCap)
    {
        u32      cap = vertCount + (vertCount >> 1) + 16;
        DVECTOR* nxy = (DVECTOR*)realloc(s_xy, ((size_t)cap + 2) * sizeof(DVECTOR));
        s16*     nz  = (s16*)realloc(s_z, ((size_t)cap + 2) * sizeof(s16));

        if (nxy != NULL) { s_xy = nxy; }
        if (nz != NULL)  { s_z = nz; }
        if (nxy == NULL || nz == NULL)
        {
            return 0;
        }
        s_vertCap = cap;
    }
    if (normCount > s_shadeCap)
    {
        u32  cap = normCount + (normCount >> 1) + 16;
        s32* ns  = (s32*)realloc(s_shade, ((size_t)cap + 2) * sizeof(s32));

        if (ns == NULL)
        {
            return 0;
        }
        s_shade    = ns;
        s_shadeCap = cap;
    }
    return s_xy != NULL && s_z != NULL && s_shade != NULL;
}

/* func_8005A900 clone (via Pc_WideLm_Transform). gte_FetchScreen0_1_2_XYZ is
 * kept because it records the PGXP shadow keyed by &xy[i]. */
static void sr_transform(const SrDrawMesh* mesh, MATRIX* mat, DVECTOR* xy, s16* z)
{
    u32 vc = mesh->nVert;
    u32 i;

    if (vc == 0)
    {
        return;
    }

    SetRotMatrix(mat);
    SetTransMatrix(mat);

    for (i = 0; i < vc; i += 3)
    {
        SVECTOR tri[3];
        u32     j;

        for (j = 0; j < 3; j++)
        {
            tri[j] = mesh->verts[SRJ_CLAMP_IDX(i + j, vc)];
        }
        gte_ldv3c(tri);
        gte_rtpt();
        gte_FetchScreen0_1_2_XYZ(&xy[i], &z[i]);
    }
}

/* func_8005AA08 clone (arg1 == 0), with RE's Q12 normals loaded as they are. */
static void sr_shade(const SrDrawMesh* mesh, s_GteScratchData2* env, s32* shade)
{
    CVECTOR  sp0;
    u32      nc = mesh->nNorm;
    u32      groups;
    u32      g;
    VECTOR3* out;

    if (nc == 0)
    {
        return;
    }

    sp0.cd = 0;
    gte_ldrgb(&sp0);

    groups = (nc + 2) / 3;

    for (g = 0; g < groups; g++)
    {
        u32 j;

        for (j = 0; j < 3; j++)
        {
            const SVECTOR* s = &mesh->norms[SRJ_CLAMP_IDX(g * 3 + j, nc)];

            env->u.normal.field_3E0[j].vx = s->vx;
            env->u.normal.field_3E0[j].vy = s->vy;
            env->u.normal.field_3E0[j].vz = s->vz;
        }

        if (g != 0)
        {
            SRJ_STRGB3_VEC((VECTOR3*)&shade[(g - 1) * 3]);
        }
        gte_ldv3c(env->u.normal.field_3E0);
        gte_nct();
    }

    out = (VECTOR3*)&shade[(groups - 1) * 3];
    gte_strgb3(&out->vx, &out->vy, &out->vz);
}

/* func_8005AC50 clone, GT3 branch only. Returns 1 when the packet arena is
 * exhausted. */
static int sr_emit(const SrDrawMesh* mesh, s_GteScratchData2* env, GsOT_TAG* ot, s32 arg2, const DVECTOR* xy,
                   const s16* z, const s32* shade, s32 var_a3, u32 uvTpage, s32 farcap, u8* pktEnd)
{
    static int warned = 0;
    union
    {
        POLY_GT3* gt3;
        PACKET*   packet;
    } poly;
    u32 pi;
    int exhausted = 0;

    poly.packet = GsOUT_PACKET_P;

    for (pi = 0; pi < mesh->nTri; pi++)
    {
        const SrDrawTri* prim = &mesh->tris[pi];
        u32              c0   = prim->v[0];
        u32              c1   = prim->v[1];
        u32              c2   = prim->v[2];
        s32              depth;
        s32              r4;

        /* F1: guard the arena before every addPrim. */
        if ((u8*)poly.packet + sizeof(POLY_GT4) > pktEnd)
        {
            if (!warned)
            {
                SH_DBG("[SR] Jill draw: packet arena exhausted; dropping remaining prims");
                warned = 1;
            }
            exhausted = 1;
            break;
        }

        depth = (z[c0] + z[c1] + z[c2] + z[c2]) >> 2; /* :4095 */
        SRJ_WHOLEMAP_DEPTH_RESCUE(depth, arg2);
        if (depth <= 0 || farcap < SRJ_FOG_CULL_DEPTH(depth, MIN(z[c0], MIN(z[c1], z[c2]))))
        {
            continue;
        }

        gte_NormalClip(*(s32*)&xy[c0], *(s32*)&xy[c1], *(s32*)&xy[c2], &r4); /* :4107 */
        if (PsyX_PGXP_TriBackface(&xy[c0], &xy[c1], &xy[c2], r4)) /* :4122 */
        {
            continue;
        }

        *(s32*)&poly.gt3->x0 = *(s32*)&xy[c0]; /* :4135 */
        *(s32*)&poly.gt3->x1 = *(s32*)&xy[c1];
        *(s32*)&poly.gt3->x2 = *(s32*)&xy[c2];
        if (SRJ_VERTEX_OOB(*(s32*)&poly.gt3->x0) || SRJ_VERTEX_OOB(*(s32*)&poly.gt3->x1) ||
            SRJ_VERTEX_OOB(*(s32*)&poly.gt3->x2))
        {
            continue;
        }

        Shadow_Copy(&poly.gt3->x0, &xy[c0]); /* :4144 SH_PGXP_PROP3 */
        Shadow_Copy(&poly.gt3->x1, &xy[c1]);
        Shadow_Copy(&poly.gt3->x2, &xy[c2]);

        if (var_a3 != 0) /* :4148 */
        {
            *(s32*)&poly.gt3->r0 = shade[prim->n[0]];
            *(s32*)&poly.gt3->r1 = shade[prim->n[1]];
            *(s32*)&poly.gt3->r2 = shade[prim->n[2]];
        }
        else
        {
            *(s32*)&poly.gt3->r0 = *(s32*)&poly.gt3->r1 = *(s32*)&poly.gt3->r2 = *(s32*)&env->field_3D8;
        }

        poly.gt3->code = ((prim->flags >> 15) * 2) | 0x34; /* :4159 */

        *(s32*)&poly.gt3->u0 = (s32)(((u32)prim->uv[0] | ((u32)prim->clut << 16)) + uvTpage); /* :4161 */
        *(s32*)&poly.gt3->u1 = (s32)(((u32)prim->uv[1] | ((u32)prim->flags << 16)) & 0xFFFFFF); /* :4162 */
        *(u16*)&poly.gt3->u2 = prim->uv[2];                                                     /* :4163 */

        /* 0x8000 = the chara-GT3 marker the renderer keys on. */
        poly.gt3->pad2 = (u16)(0x8000u | SRJ_SCREEN_Z_TO_FOG(z[c0]));
        poly.gt3->p1   = SRJ_SCREEN_Z_TO_FOG(z[c1]); /* :4170 */
        poly.gt3->p2   = SRJ_SCREEN_Z_TO_FOG(z[c2]);

        setlen(poly.gt3, 9);
        SRJ_CLAMP_OT_DEPTH(depth, arg2);
        addPrim(&ot[(depth >> arg2) >> 2], poly.gt3); /* :4177 */
        poly.gt3++;
    }

    GsOUT_PACKET_P = poly.packet; /* :4302 */
    return exhausted;
}

/* Pc_WideLm_DrawPart's per-part sequence (= func_80057090 lit dispatch +
 * func_8005A21C) for one joint mesh. Returns 1 when the arena ran out. */
static int sr_draw_part(const SrDrawMesh* mesh, GsOT_TAG* otTag, s32 arg2, MATRIX* viewMat, MATRIX* worldMat,
                        u8* pktEnd)
{
    s_GteScratchData2 env;
    s16               var_v1;
    s32               var_a3;
    u32               uvTpage;
    s32               farcap;

    if (mesh == NULL || mesh->nVert == 0 || mesh->nTri == 0)
    {
        return 0;
    }
    if (!sr_bufs_ensure(mesh->nVert, mesh->nNorm))
    {
        return 0;
    }

    /* func_80057090:2189 -- light vector into this joint's space. */
    if (worldMat != NULL && g_WorldEnvWork.field_0 != 0)
    {
        func_80057228(worldMat, g_WorldEnvWork.field_54, &g_WorldEnvWork.field_58, &g_WorldEnvWork.field_60);
    }
    /* Palette delta: func_8003DD74(Harry, 0) is 0, and Jill's clut words are
     * virtual pool keys that a delta would move to another slot. */
    g_WorldEnvWork.field_14C = 0;

    /* func_8005A21C:3682-3720 with the no-CPU-fog alpha: character fog is owned
     * by the per-vertex fog bytes alone (the wide drawer's choice). */
    var_v1 = 256 << 4;
    switch (g_WorldEnvWork.field_0)
    {
        case 0:
            func_8005A42C((s_GteScratchData*)&env, var_v1);
            break;

        case 1:
            func_8005A478((s_GteScratchData*)&env, var_v1);
            SetColorMatrix(&g_WorldEnvWork.field_2C);
            gte_lddqa(g_WorldEnvWork.field_4C);
            gte_lddqb_0();
            break;

        case 2:
            func_8005A838((s_GteScratchData*)&env, var_v1);
            SetColorMatrix(&g_WorldEnvWork.field_2C);
            gte_lddqa(g_WorldEnvWork.field_4C);
            gte_lddqb_0();
            break;
    }

    var_a3  = g_WorldEnvWork.field_0;              /* :4047 */
    uvTpage = (u32)g_WorldEnvWork.field_14C << 16; /* :4048 */

    farcap = 0x79C << (arg2 + 2); /* :4050-4052 */
    if (g_WorldEnvWork.isFogEnabled)
    {
        farcap = MIN(farcap, SRJ_FOG_FAR_DIST());
    }
    SRJ_WHOLEMAP_FARCAP(farcap);

    sr_transform(mesh, viewMat, s_xy, s_z);
    if (var_a3 != 0)
    {
        sr_shade(mesh, &env, s_shade);
    }
    return sr_emit(mesh, &env, otTag, arg2, s_xy, s_z, s_shade, var_a3, uvTpage, farcap, pktEnd);
}

static void sr_rig_build(const s_SubCharacter* player)
{
    SVECTOR r;
    int     j, k;

    /* formats 5.3: yaw 0 faces +X; RotMatrix({0, yaw, 0}) maps +X onto RE's
     * walk vector (cos a, 0, -sin a), the same direction SH moves along. */
    r.vx  = 0;
    r.vy  = (short)Sr_ReYawFromSh(player->rotation.vy);
    r.vz  = 0;
    r.pad = 0;
    RotMatrix(&r, &s_coords[0].coord);
    s_coords[0].coord.t[0] = Q12_TO_Q8(player->position.vx);
    s_coords[0].coord.t[1] = Q12_TO_Q8(player->position.vy);
    s_coords[0].coord.t[2] = Q12_TO_Q8(player->position.vz);
    s_coords[0].super      = NULL;
    s_coords[0].flg        = 0;

    for (j = 0; j < SR_JOINTS; j++)
    {
        GsCOORDINATE2* c = &s_coords[1 + j];
        int            p = g_SrJillEmd.parent[j];

        /* Raw file angles, no negation (formats 0.3 / checklist 6). */
        r.vx = g_SrJillAnim.rot[j][0];
        r.vy = g_SrJillAnim.rot[j][1];
        r.vz = g_SrJillAnim.rot[j][2];
        RotMatrix(&r, &c->coord);
        for (k = 0; k < 3; k++)
        {
            c->coord.t[k] = SrJill_ReToQ8((j == 0) ? g_SrJillAnim.root[k] : g_SrJillEmd.relPos[j][k]);
        }
        c->super = (p >= 0 && p < j) ? &s_coords[1 + p] : &s_coords[0];
        /* The hierarchy cache is keyed on flg; every link is rewritten each
         * frame, so none may be trusted. */
        c->flg = 0;
    }
}

void SrJill_Draw(void* ot, int arg2)
{
    static int      s_warnTex = 0;
    static uint32_t s_dbgFrame;
    GsOT*           gsOt = (GsOT*)ot;
    GsOT_TAG*       otTag;
    u8*             pktEnd;
    MATRIX          viewMat;
    MATRIX          worldMat;
    DVECTOR         sp60;
    s32             temp_a1;
    s16             var_fp, var_s3, var_s4, var_s5, var_s6, var_s7;
    int             j;

    if (!Sr_Active() || !g_SrJillReady || gsOt == NULL)
    {
        return;
    }

    SrJill_RefreshScale();
    if (!SrJill_EnsureTexture())
    {
        /* Drawing with an unregistered virtual clut only produces [CLUTDROP]
         * spam for prims PsyCross drops anyway. */
        if (!s_warnTex)
        {
            s_warnTex = 1;
            SH_DBG("[SR] Jill not drawn: skin texture not registered");
        }
        return;
    }

    pktEnd = (u8*)Pc_PacketBuf_End(); /* F1 */
    if (pktEnd == NULL)
    {
        return;
    }

    sr_rig_build(&g_SysWork.playerWork.player);

    /* func_800571D0 case 0: the default character layer bias. */
    otTag = gsOt->org + 2;

    var_s5 = SHRT_MAX;
    var_s6 = SHRT_MAX;
    var_s4 = SHRT_MAX;
    var_s7 = -SHRT_MAX;
    var_fp = -SHRT_MAX;
    var_s3 = -SHRT_MAX;

    for (j = 0; j < SR_JOINTS; j++)
    {
        const SrDrawMesh* mesh = (j == 14) ? SrJill_HandMesh(SrJill_VisibleWeapon()) : &g_SrJillBody[j];

        /* First person: the eye sits in her head (joint 1, a leaf off the torso). */
        if (j == 1 && g_PcHideHarryFpsBody)
        {
            continue;
        }

        Vw_CoordToWorldAndViewMatrices(&s_coords[1 + j], &worldMat, &viewMat);
        if (sr_draw_part(mesh, otTag, arg2, &viewMat, &worldMat, pktEnd))
        {
            break;
        }

        /* func_80045534:448 -- every drawn bone origin widens the fog veil box. */
        if (g_WorldEnvWork.isFogEnabled)
        {
            gte_SetRotMatrix(&viewMat);
            gte_SetTransMatrix(&viewMat);
            gte_ldvxy0_Zero();
            gte_ldvz0();
            gte_rtps();
            gte_stsxy(&sp60);
            temp_a1 = gte_stSZ3();

            if (sp60.vx < var_s5)
            {
                var_s5 = sp60.vx;
            }
            if (var_s7 < sp60.vx)
            {
                var_s7 = sp60.vx;
            }
            if (sp60.vy < var_s6)
            {
                var_s6 = sp60.vy;
            }
            if (var_fp < sp60.vy)
            {
                var_fp = sp60.vy;
            }
            if (temp_a1 < var_s4)
            {
                var_s4 = temp_a1;
            }
            if (var_s3 < temp_a1)
            {
                var_s3 = temp_a1;
            }
        }
    }

    /* Tail of func_80045534 (bodyprog_bone_80044F14.c:504-551): the per-
     * character fog veil quad. It already references the player's own bones
     * and position for the depth reference, which stay valid because Harry
     * keeps animating underneath. */
    if (g_WorldEnvWork.isFogEnabled)
    {
        q3_12 arg4 = Q8_TO_Q12(CHARA_FILE_INFOS[Chara_Harry].field_6);
        s32   temp_s1_2, temp_s1_3, temp_s0, temp_s1_4, temp_v1, temp_a0;
        s32   var_s3_2, var_s2, var_v0_2, var_v0_4, var_v0_5, geomScreen;

        temp_s1_2 = g_SysWork.playerBoneCoords[1].coord.t[1];
        temp_s1_2 = CLAMP(temp_s1_2, Q8(-2.0f), Q8(0.0f));

        temp_s1_2 += Q12_TO_Q8(g_SysWork.playerWork.player.position.vy);
        temp_s1_3  = Math_MulFixed(Q12_TO_Q8(g_SysWork.playerWork.player.position.vx), GsWSMATRIX.m[2][0], Q12_SHIFT);
        temp_s0    = Math_MulFixed(temp_s1_2, GsWSMATRIX.m[2][1], Q12_SHIFT);
        temp_s1_4  = ((temp_s1_3 + temp_s0) +
                     Math_MulFixed(Q12_TO_Q8(g_SysWork.playerWork.player.position.vz), GsWSMATRIX.m[2][2], Q12_SHIFT)) +
                    GsWSMATRIX.t[2];

        var_s3_2 = (var_s4 + var_s3) >> 1;
        temp_v1  = var_s3_2 - ((var_s3 - var_s4) >> 1);

        temp_a0 = temp_v1 - 0x33;

        if (temp_s1_4 >= (temp_v1 - 0x41A))
        {
            if (temp_s1_4 < (temp_v1 - 0x1A))
            {
                var_v0_2  = temp_s1_4 + 0x3E7;
                var_v0_2 -= temp_a0;
                var_v0_2  = Q12(var_v0_2);

                if (var_v0_2 < 0)
                {
                    var_v0_2 += 0x3FF;
                }

                var_s3_2 += Math_MulFixed(temp_a0 - var_s3_2, var_v0_2 >> 10, Q12_SHIFT);
            }
            else if (temp_s1_4 < temp_a0)
            {
                var_s3_2 = temp_a0;
            }
            else if (temp_s1_4 < var_s3_2)
            {
                var_s3_2 = temp_s1_4;
            }
        }

        var_s3_2 = MAX(var_s3_2, 4);

        var_s2 = Q8_TO_Q12(var_s4) - arg4;
        var_s2 = MAX(var_s2, 0);

        geomScreen = ReadGeomScreen();
        var_v0_4   = Q12_TO_Q8(arg4) * geomScreen;

        if (var_s4 >= 5)
        {
            var_v0_5 = (var_v0_4 / var_s4) + 2;
        }
        else
        {
            var_v0_5 = (var_v0_4 / 4) + 2;
        }

        Gfx_FogOverlayQuadDraw(var_s5 - var_v0_5, var_s6 - var_v0_5, var_s7 + var_v0_5, var_fp + var_v0_5,
                               var_s3_2 * 16, var_s2, gsOt, arg2);
    }

    if (g_SrCfgDebug && (s_dbgFrame++ % 120) == 0)
    {
        SH_DBG("[SR] Jill draw: pos=(%d,%d,%d) shYaw=%d motion=%d frame=%d weapon=%d light=%d fog=%d",
               (int)g_SysWork.playerWork.player.position.vx, (int)g_SysWork.playerWork.player.position.vy,
               (int)g_SysWork.playerWork.player.position.vz, (int)g_SysWork.playerWork.player.rotation.vy,
               g_SrJillAnim.motion, g_SrJillAnim.frame, SrJill_VisibleWeapon(), (int)g_WorldEnvWork.field_0,
               (int)g_WorldEnvWork.isFogEnabled);
    }
}

/* Same chain as SrJill_Draw for any other RE rig (the zombies). The fog veil
 * quad is the player's own depth reference, so instances go without it. */
void SrRig_DrawInstance(const SrDrawMesh* const body[SR_JOINTS], const SrAnim* a, const SrEmd* emd,
                        const int32_t posQ12[3], int reYaw, void* ot, int arg2)
{
    static GsCOORDINATE2 s_icoords[1 + SR_JOINTS];
    GsOT*                gsOt = (GsOT*)ot;
    u8*                  pktEnd;
    MATRIX               viewMat;
    MATRIX               worldMat;
    SVECTOR              r;
    int                  j, k;

    if (!Sr_Active() || gsOt == NULL || a == NULL || emd == NULL)
    {
        return;
    }
    pktEnd = (u8*)Pc_PacketBuf_End();
    if (pktEnd == NULL)
    {
        return;
    }

    r.vx  = 0;
    r.vy  = (short)reYaw;
    r.vz  = 0;
    r.pad = 0;
    RotMatrix(&r, &s_icoords[0].coord);
    for (k = 0; k < 3; k++)
    {
        s_icoords[0].coord.t[k] = Q12_TO_Q8(posQ12[k]);
    }
    s_icoords[0].super = NULL;
    s_icoords[0].flg   = 0;

    for (j = 0; j < SR_JOINTS; j++)
    {
        GsCOORDINATE2* c = &s_icoords[1 + j];
        int            p = emd->parent[j];

        r.vx = a->rot[j][0];
        r.vy = a->rot[j][1];
        r.vz = a->rot[j][2];
        RotMatrix(&r, &c->coord);
        for (k = 0; k < 3; k++)
        {
            c->coord.t[k] = SrJill_ReToQ8((j == 0) ? a->root[k] : emd->relPos[j][k]);
        }
        c->super = (p >= 0 && p < j) ? &s_icoords[1 + p] : &s_icoords[0];
        c->flg   = 0;
    }

    for (j = 0; j < SR_JOINTS; j++)
    {
        if (body[j] == NULL || body[j]->nTri == 0)
        {
            continue;
        }
        Vw_CoordToWorldAndViewMatrices(&s_icoords[1 + j], &worldMat, &viewMat);
        if (sr_draw_part(body[j], gsOt->org + 2, arg2, &viewMat, &worldMat, pktEnd))
        {
            break;
        }
    }
}
