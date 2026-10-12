/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SR_JILL_INTERNAL_H
#define SR_JILL_INTERNAL_H

/* Private to the jill module (sr_anim.c, sr_jill.c, sr_jill_draw.c). Include
 * after "game.h" (MATRIX/SVECTOR) and "silentresident/sr.h". */

#include <stdint.h>

/* One triangle ready for the cloned lit emit: material already rebased onto
 * the virtual pool slot, so the emit only packs words. */
typedef struct
{
    uint16_t v[3];
    uint16_t n[3];
    uint16_t uv[3]; /* u | v << 8 */
    uint16_t clut;  /* virtual clut word of slot SR_JILL_POOL_SLOT */
    uint16_t flags; /* GT3 tpage halfword low byte; bit 15 = semi-transparent */
} SrDrawTri;

/* A joint mesh in SH bone-local Q8 units. Verts are pre-scaled so the coord
 * matrices stay orthonormal: func_80057228 rotates the light by the world
 * matrix and a scaled matrix would dim the shading. */
typedef struct
{
    uint16_t   nVert, nNorm, nTri;
    SVECTOR*   verts;
    SVECTOR*   norms; /* RE Q12 unit normals, unshifted */
    SrDrawTri* tris;
} SrDrawMesh;

/* RE units -> SH bone units (Q8, 1 m = 256), rounded. */
static inline int32_t SrJill_ReToQ8(int32_t re)
{
    int32_t q12 = Sr_ReToQ12(re);
    return (q12 >= 0) ? ((q12 + 8) >> 4) : -((-q12 + 8) >> 4);
}

/* sr_anim.c: CPU evaluation of the RE rig (formats 5.3). conv maps RE units
 * to the output space (identity for RE units, Sr_ReToQ12 for world Q12) and
 * is applied to the bind offsets and the animated root; rootT is the entity
 * position already in output units; reYaw is RE 12-bit yaw. out[j] = joint
 * j's world matrix (rotation Q12, translation in output units). */
void SrJill_EvalRig(const SrAnim* a, const SrEmd* emd, int reYaw, const int32_t rootT[3],
                    int32_t (*conv)(int32_t), MATRIX out[SR_JOINTS]);
/* p = m.t + m.R * v, Psy-Q rounding (sum then >> 12), 64-bit. */
void SrJill_MatApply(const MATRIX* m, const int32_t v[3], int32_t out[3]);

/* sr_jill.c */
extern SrDrawMesh g_SrJillBody[SR_JOINTS];
extern int        g_SrJillReady;   /* body meshes + decoded skin present */
/* Joint-14 mesh for an RE weapon id: the EMW hand mesh when the weapon is
 * armed and its EMW exists, else CHAR11's own mesh 14 (formats 1.2: the W10
 * mesh is never drawn). Builds and caches lazily. */
const SrDrawMesh* SrJill_HandMesh(int reWeaponId);
/* Rebuilds every scaled mesh when sr_scale_pct changed since the last build. */
void SrJill_RefreshScale(void);
/* Registers (or re-registers after a pool reset) the two skin rows. Needs GL.
 * Returns 1 when both rows are live. */
int SrJill_EnsureTexture(void);
uint16_t SrJill_ClutWord(int row);

#endif /* SR_JILL_INTERNAL_H */
