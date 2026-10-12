/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident, module jill: RE1 joint animation (Joint_move), bank
 * selection and the CPU rig evaluation shared by the draw and the muzzle.
 *
 * Ported from the RE1 PC decomp, PlayerAnimations.cpp Joint_move
 * (0x0048b700) and GteMatrix.cpp fp_lerp (0x0040a3b0); file layout per
 * work/recon_re1_formats.md sections 2, 5 and 6. Every file read goes through
 * rd16 on a const uint8_t* with a bounds check: the decomp walks these tables
 * with 32-bit pointer arithmetic that is not valid on the 64-bit port. */

#include "game.h"

#include <string.h>

#include "sh_log.h"
#include "silentresident/sr.h"
#include "silentresident/sr_jill_internal.h"

SrAnim g_SrJillAnim;

static int s_visibleWeapon = SR_WPN_NONE;

static uint16_t rd16(const uint8_t* p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static int16_t rd16s(const uint8_t* p)
{
    return (int16_t)rd16(p);
}

void SrAnim_Reset(SrAnim* a)
{
    int k;

    if (a == NULL)
    {
        return;
    }
    memset(a, 0, sizeof(*a));
    /* ResetJointTransforms (0x0048bad0): joint t = bind offset. Only joint 0's
     * t is animated, so the root starts at its bind position until the first
     * Joint_move overwrites it. */
    if (g_SrJillEmd.file != NULL)
    {
        for (k = 0; k < 3; k++)
        {
            a->root[k] = g_SrJillEmd.relPos[0][k];
        }
    }
}

void SrAnim_NewMotion(SrAnim* a, int motion)
{
    if (a == NULL)
    {
        return;
    }
    a->motion = (uint8_t)motion;
    a->frame  = 0;
    a->timing = 0;
    a->blend  = 3;
}

/* Truncating Q12 product, the decomp's (x + (x >> 31 & 0xFFF)) >> 12. */
static int32_t q12_trunc(int32_t x)
{
    return x / 4096;
}

int SrAnim_JointMove(SrAnim* a, const SrBank* bank, int reverse, int step)
{
    static int     s_warnBank = 0, s_warnMotion = 0, s_warnFrame = 0;
    const uint8_t* mt;
    const uint8_t* entry;
    const uint8_t* fd;
    unsigned       count, off, slot, fidx, tim;
    int            hdrBase, stride, jointCount, j, k;
    size_t         fdOff;

    if (a == NULL)
    {
        return 1;
    }

    /* Joint_move:1217 -- hold the current pose while the slot's timing runs. */
    if (a->timing > 1)
    {
        a->timing--;
        return 0;
    }

    if (bank == NULL || bank->emr == NULL || bank->edd == NULL || bank->emrSize < 8)
    {
        if (!s_warnBank)
        {
            s_warnBank = 1;
            SH_DBG("[SR] JointMove: missing animation bank (motion %d); pose held", a->motion);
        }
        return 1;
    }

    if ((size_t)a->motion * 4 + 4 > bank->eddSize ||
        (bank->motionCount > 0 && a->motion >= bank->motionCount))
    {
        if (!s_warnMotion)
        {
            s_warnMotion = 1;
            SH_DBG("[SR] JointMove: motion %d out of range (bank has %d)", a->motion, bank->motionCount);
        }
        return 1;
    }

    mt    = bank->edd + (size_t)a->motion * 4;
    count = rd16(mt);
    off   = rd16(mt + 2) & ~3u;
    if (count == 0)
    {
        return 1;
    }
    /* A behaviour may switch banks without NewMotion; the decomp then reads
     * past the table. Restarting the motion is the closest in-bounds reading. */
    if (a->frame >= count)
    {
        a->frame = 0;
    }

    /* Joint_move:1233 -- reverse playback mirrors the slot index. */
    slot = reverse ? (count - 1 - a->frame) : a->frame;
    if ((size_t)off + (size_t)slot * 4 + 4 > bank->eddSize)
    {
        if (!s_warnFrame)
        {
            s_warnFrame = 1;
            SH_DBG("[SR] JointMove: motion %d slot %u outside the motion table", a->motion, slot);
        }
        return 1;
    }
    entry = bank->edd + off + (size_t)slot * 4;
    fidx  = rd16(entry);
    tim   = rd16(entry + 2);

    /* Joint_move:1238 -- the header's frame base is aligned the signed way and
     * the stride is (short)/2 halfwords, exactly as the decomp computes them. */
    {
        int16_t hs = rd16s(bank->emr + 2);

        hdrBase = ((hs + ((hs >> 31) & 3)) >> 2) * 4;
        stride  = (rd16s(bank->emr + 6) / 2) * 2;
    }
    jointCount = bank->jointCount > 0 ? bank->jointCount : (rd16(bank->emr + 4) & 0xFF);
    if (jointCount > SR_JOINTS)
    {
        jointCount = SR_JOINTS;
    }

    fdOff = (size_t)hdrBase + (size_t)fidx * (size_t)stride;
    if (hdrBase < 0 || stride <= 0 || fdOff + 12 + (size_t)jointCount * 6 > bank->emrSize)
    {
        if (!s_warnFrame)
        {
            s_warnFrame = 1;
            SH_DBG("[SR] JointMove: motion %d frame %u outside the bank", a->motion, fidx);
        }
        return 1;
    }
    fd = bank->emr + fdOff;

    /* entity_extract_anim_vertex (0x0048bb60) reads the displacement of the
     * slot last applied, which is what this holds through timing > 1. */
    for (k = 0; k < 3; k++)
    {
        a->disp[k] = rd16s(fd + 6 + k * 2);
    }

    /* Root x is never blended (Joint_move:1252). */
    a->root[0] = rd16s(fd);

    if (a->blend == 0)
    {
        a->root[1] = rd16s(fd + 2);
        a->root[2] = rd16s(fd + 4);
        for (j = 0; j < jointCount; j++)
        {
            if (a->jflags[j] & 0x10)
            {
                continue;
            }
            for (k = 0; k < 3; k++)
            {
                a->rot[j][k] = rd16s(fd + 12 + j * 6 + k * 2);
            }
        }
    }
    else
    {
        int st    = (step > 0) ? step : 0x400;
        int blend = a->blend;
        int inv   = (0x1000 / st) - blend;
        int wc    = blend * st;
        int wt    = inv * st;

        a->root[1] = q12_trunc((int32_t)rd16s(fd + 2) * wt) + q12_trunc(a->root[1] * wc);
        a->root[2] = rd16s(fd + 4);

        for (j = 0; j < jointCount; j++)
        {
            if (a->jflags[j] & 0x10)
            {
                continue;
            }
            /* Joint_move:1282 -- unwrap only on the first blend step, so a
             * 359->1 degree change blends the short way round. */
            if (inv == 1)
            {
                for (k = 2; k >= 0; k--)
                {
                    int16_t  tgt  = rd16s(fd + 12 + j * 6 + k * 2);
                    int16_t  cur  = a->rot[j][k];
                    uint16_t diff = (uint16_t)(tgt - cur + 0x800);

                    if (diff > 0x1000)
                    {
                        a->rot[j][k] = (int16_t)(cur + ((diff & 0x8000) ? -0x1000 : 0x1000));
                    }
                }
            }
            /* fp_lerp (0x0040a3b0). */
            for (k = 0; k < 3; k++)
            {
                int32_t tgt = rd16s(fd + 12 + j * 6 + k * 2);
                int32_t cur = a->rot[j][k];

                a->rot[j][k] = (int16_t)(q12_trunc(tgt * wt) + q12_trunc(cur * wc));
            }
        }
        a->blend--;
    }

    /* Joint_move:1302 -- only the low byte of timing is stored. */
    a->timing = (uint8_t)tim;
    a->frame++;
    if ((int)count - 1 < (int)a->frame)
    {
        a->frame = 0;
        return 1;
    }
    return 0;
}

int SrAnim_MotionLength(const SrBank* bank, int motion)
{
    if (bank == NULL || bank->edd == NULL || motion < 0 || (size_t)motion * 4 + 4 > bank->eddSize)
    {
        return 0;
    }
    return rd16(bank->edd + (size_t)motion * 4);
}

const SrBank* SrJill_BodyBank(void)
{
    return &g_SrJillEmd.body;
}

const SrBank* SrJill_WeaponBank(void)
{
    const SrEmw* w = SrData_Weapon(s_visibleWeapon);

    if (w == NULL && s_visibleWeapon != SR_WPN_NONE)
    {
        w = SrData_Weapon(SR_WPN_NONE);
    }
    return (w != NULL) ? &w->bank : NULL;
}

void SrJill_SetVisibleWeapon(int reWeaponId)
{
    /* Pure SR state, so it is gated on the config rather than Sr_Active: a
     * save restored while the gate is still settling must still land. */
    if (!g_SrCfgEnabled)
    {
        return;
    }
    if (reWeaponId < 0)
    {
        reWeaponId = SR_WPN_NONE;
    }
    if (reWeaponId != SR_WPN_NONE && SrData_Weapon(reWeaponId) == NULL)
    {
        SH_DBG("[SR] weapon %d has no EMW; Jill shown unarmed (W10)", reWeaponId);
        reWeaponId = SR_WPN_NONE;
    }
    if (reWeaponId != s_visibleWeapon && g_SrCfgDebug)
    {
        SH_DBG("[SR] visible weapon %d -> %d", s_visibleWeapon, reWeaponId);
    }
    s_visibleWeapon = reWeaponId;
    if (g_SrJillReady)
    {
        (void)SrJill_HandMesh(reWeaponId);
    }
}

int SrJill_VisibleWeapon(void)
{
    return s_visibleWeapon;
}

/* GTE MVMVA with sf=1 sums the three products and shifts once (floor), so do
 * the same in 64 bits. Not PsyCross MulMatrix0/ApplyMatrixLV: those load the
 * GTE rotation register, and the muzzle query runs between SH draws. */
static void mat_mul(const MATRIX* a, const MATRIX* b, MATRIX* o)
{
    int i, k;

    for (i = 0; i < 3; i++)
    {
        for (k = 0; k < 3; k++)
        {
            int64_t s = (int64_t)a->m[i][0] * b->m[0][k] + (int64_t)a->m[i][1] * b->m[1][k] +
                        (int64_t)a->m[i][2] * b->m[2][k];

            o->m[i][k] = (short)(s >> 12);
        }
    }
}

void SrJill_MatApply(const MATRIX* m, const int32_t v[3], int32_t out[3])
{
    int i;

    for (i = 0; i < 3; i++)
    {
        int64_t s = (int64_t)m->m[i][0] * v[0] + (int64_t)m->m[i][1] * v[1] + (int64_t)m->m[i][2] * v[2];

        out[i] = (int32_t)(m->t[i] + (s >> 12));
    }
}

/* formats 5.3: PC RotMatrix + its Y-negating LV/SV helpers equal Psy-Q
 * RotMatrix + plain products, so the raw file angles go straight in. */
void SrJill_EvalRig(const SrAnim* a, const SrEmd* emd, int reYaw, const int32_t rootT[3],
                    int32_t (*conv)(int32_t), MATRIX out[SR_JOINTS])
{
    MATRIX  ent;
    SVECTOR r;
    int     j, k;

    r.vx = 0;
    r.vy = (short)reYaw;
    r.vz = 0;
    r.pad = 0;
    RotMatrix(&r, &ent);
    for (k = 0; k < 3; k++)
    {
        ent.t[k] = rootT[k];
    }

    for (j = 0; j < SR_JOINTS; j++)
    {
        const MATRIX* base;
        MATRIX        local;
        int32_t       lt[3];
        int           p = emd->parent[j];

        r.vx = a->rot[j][0];
        r.vy = a->rot[j][1];
        r.vz = a->rot[j][2];
        RotMatrix(&r, &local);

        /* Parents always precede children (formats 2.3); anything else is a
         * corrupt armature and hangs off the entity rather than reading an
         * unevaluated matrix. */
        base = (p >= 0 && p < j) ? &out[p] : &ent;
        for (k = 0; k < 3; k++)
        {
            lt[k] = conv((j == 0) ? a->root[k] : emd->relPos[j][k]);
        }
        mat_mul(base, &local, &out[j]);
        SrJill_MatApply(base, lt, out[j].t);
    }
}
