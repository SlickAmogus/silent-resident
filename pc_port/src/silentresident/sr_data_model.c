/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident re1data: RE1 EMD / EMW / TMD / IVM parsing.
 * Layouts per recon_re1_formats sections 1-3 and 8. The decomp walks these
 * files with 32-bit pointer arithmetic (base + offset casts); here every field
 * is an LE read at a bounds-checked offset from the owning buffer. */

#include <stdlib.h>
#include <string.h>

#include "sh_log.h"
#include "sr_data_internal.h"

#define SR_TMD_ID       0x41
#define SR_TMD_OBJ_SIZE 28

SrEmd g_SrJillEmd;

/* g_weaponPathTable, Jill block (LoadEquippedWeaponAnimation 0x00462620). */
static const char* const s_weaponFile[] = {
    "Players/W10.EMW", /* 0 unarmed */
    "Players/W11.EMW", /* 1 knife */
    "Players/W12.EMW", /* 2 Beretta */
    "Players/W13.EMW", /* 3 shotgun */
    "Players/W14.EMW", /* 4 */
    "Players/W14.EMW", /* 5 */
    "Players/W15.EMW", /* 6 */
    "Players/W16.EMW", /* 7 */
    "Players/W16.EMW", /* 8 */
    "Players/W16.EMW", /* 9 */
    "Players/W17.EMW", /* 10 */
    "Players/W1B.EMW", /* 11 */
    "Players/W18.EMW", /* 12 */
    "Players/W08.EMW", /* 13 */
};
#define SR_WEAPON_IDS ((int)(sizeof(s_weaponFile) / sizeof(s_weaponFile[0])))

static SrEmw   s_weapon[SR_WEAPON_IDS];
/* 0 untried, 1 loaded, 2 failed: a missing EMW is looked up once, not every
 * time the gun FSM asks. */
static uint8_t s_weaponState[SR_WEAPON_IDS];

/* ------------------------------------------------------------------------- */
/* TMD                                                                        */
/* ------------------------------------------------------------------------- */

void SrData_FreeMesh(SrMesh* m)
{
    if (m == NULL)
        return;
    free(m->verts);
    free(m->norms);
    free(m->tris);
    memset(m, 0, sizeof(*m));
}

/* Corner indices for the packet kinds; GT4 is split (0,1,2),(1,3,2) because
 * PSX quads are Z-ordered, not a fan. */
typedef struct
{
    int  nTri;
    int  need;    /* minimum ilen (body words) */
    char known;
} SrPrimKind;

static SrPrimKind sr_prim_kind(uint8_t mode)
{
    SrPrimKind k = { 0, 0, 0 };
    switch (mode & 0xFD) /* ABE (bit 1) only changes blending, not layout */
    {
        case 0x34: k.nTri = 1; k.need = 6; k.known = 1; break; /* GT3 */
        case 0x3C: k.nTri = 2; k.need = 8; k.known = 1; break; /* GT4 */
        case 0x24: k.nTri = 1; k.need = 5; k.known = 1; break; /* FT3 */
        case 0x30: k.nTri = 1; k.need = 4; k.known = 1; break; /* G3 */
        default: break;
    }
    return k;
}

static int sr_tri_fill(SrTri* t, const uint16_t v[3], const uint16_t n[3], const uint8_t uv[3][2], uint16_t cba,
                       uint16_t tsb, uint8_t mode, const uint8_t rgb[3], int nVert, int nNorm)
{
    int c;
    for (c = 0; c < 3; c++)
    {
        if (v[c] >= nVert || n[c] >= nNorm)
            return 0;
    }
    memset(t, 0, sizeof(*t));
    for (c = 0; c < 3; c++)
    {
        t->v[c]     = v[c];
        t->n[c]     = n[c];
        t->uv[c][0] = uv[c][0];
        t->uv[c][1] = uv[c][1];
    }
    t->clut  = cba;
    t->tpage = tsb;
    t->mode  = mode;
    if (rgb != NULL)
    {
        t->rgb[0] = rgb[0];
        t->rgb[1] = rgb[1];
        t->rgb[2] = rgb[2];
    }
    return 1;
}

int SrData_ParseTmd(const uint8_t* tmd, size_t size, int objIdx, SrMesh* out)
{
    const uint8_t* obj;
    uint32_t       vertTop, nVert, normTop, nNorm, primTop, nPrim, nobj, i;
    size_t         p;
    int            maxTri = 0, nTri = 0, unknown = 0, badIdx = 0;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    /* The id word is not checked: Jill/Chris EMDs store 0x41 there, but most
     * enemy EMDs store the mesh section's byte length instead (EM1100: 0x62a0),
     * and the RE1 renderer overwrites the header with {0x41,1,1} per object
     * anyway, so only the object table decides validity. */
    if (tmd == NULL || size < 12)
    {
        SH_DBG("[SR] re1data: TMD too small");
        return 0;
    }
    if (g_SrCfgDebug && SrRd32(tmd) != SR_TMD_ID)
        SH_DBG("[SR] re1data: TMD id word %#x (section length form)", (unsigned)SrRd32(tmd));
    nobj = SrRd32(tmd + 8);
    if (objIdx < 0 || (uint32_t)objIdx >= nobj || 12 + ((size_t)objIdx + 1) * SR_TMD_OBJ_SIZE > size)
    {
        SH_DBG("[SR] re1data: TMD object %d out of range (nobj %u)", objIdx, (unsigned)nobj);
        return 0;
    }

    /* Offsets are relative to the object table (TMD+12): flags 0 = FIXP off. */
    obj     = tmd + 12 + (size_t)objIdx * SR_TMD_OBJ_SIZE;
    vertTop = SrRd32(obj + 0);
    nVert   = SrRd32(obj + 4);
    normTop = SrRd32(obj + 8);
    nNorm   = SrRd32(obj + 12);
    primTop = SrRd32(obj + 16);
    nPrim   = SrRd32(obj + 20);

    if (nVert > 0xFFFF || nNorm > 0xFFFF || (size_t)vertTop + 12 + (size_t)nVert * 8 > size ||
        (size_t)normTop + 12 + (size_t)nNorm * 8 > size || (size_t)primTop + 12 > size)
    {
        SH_DBG("[SR] re1data: TMD object %d tables out of bounds", objIdx);
        return 0;
    }

    /* Pass 1: validate every packet so pass 2 can read without re-checking. */
    p = 12 + (size_t)primTop;
    for (i = 0; i < nPrim; i++)
    {
        SrPrimKind k;
        uint8_t    ilen;
        if (p + 4 > size)
        {
            SH_DBG("[SR] re1data: TMD object %d primitive %u header out of bounds", objIdx, (unsigned)i);
            return 0;
        }
        ilen = tmd[p + 1];
        if (p + 4 + (size_t)ilen * 4 > size)
        {
            SH_DBG("[SR] re1data: TMD object %d primitive %u body out of bounds", objIdx, (unsigned)i);
            return 0;
        }
        k = sr_prim_kind(tmd[p + 3]);
        if (k.known && ilen >= k.need)
            maxTri += k.nTri;
        p += 4 + (size_t)ilen * 4;
    }

    out->nVert = (uint16_t)nVert;
    out->nNorm = (uint16_t)nNorm;
    out->verts = (SrVec4s*)calloc(nVert ? nVert : 1, sizeof(SrVec4s));
    out->norms = (SrVec4s*)calloc(nNorm ? nNorm : 1, sizeof(SrVec4s));
    out->tris  = (SrTri*)calloc(maxTri ? (size_t)maxTri : 1, sizeof(SrTri));
    if (out->verts == NULL || out->norms == NULL || out->tris == NULL)
    {
        SrData_FreeMesh(out);
        return 0;
    }
    for (i = 0; i < nVert; i++)
    {
        const uint8_t* s = tmd + 12 + vertTop + (size_t)i * 8;
        out->verts[i].x  = SrRdS16(s + 0);
        out->verts[i].y  = SrRdS16(s + 2);
        out->verts[i].z  = SrRdS16(s + 4);
        out->verts[i].pad = SrRdS16(s + 6);
    }
    for (i = 0; i < nNorm; i++)
    {
        const uint8_t* s = tmd + 12 + normTop + (size_t)i * 8;
        out->norms[i].x  = SrRdS16(s + 0);
        out->norms[i].y  = SrRdS16(s + 2);
        out->norms[i].z  = SrRdS16(s + 4);
        out->norms[i].pad = SrRdS16(s + 6);
    }

    /* Pass 2: decode. Index words are {u16 normal, u16 vertex}. */
    p = 12 + (size_t)primTop;
    for (i = 0; i < nPrim; i++)
    {
        const uint8_t* b    = tmd + p + 4;
        uint8_t        ilen = tmd[p + 1];
        uint8_t        mode = tmd[p + 3];
        SrPrimKind     k    = sr_prim_kind(mode);
        uint16_t       v[4], n[4], tv[3], tn[3];
        uint8_t        uv[4][2], tuv[3][2];
        uint16_t       cba = 0, tsb = 0;
        uint8_t        rgb[3] = { 0, 0, 0 };
        int            c;

        p += 4 + (size_t)ilen * 4;
        if (!k.known || ilen < k.need)
        {
            unknown++;
            continue;
        }
        memset(uv, 0, sizeof(uv));

        switch (mode & 0xFD)
        {
            case 0x34: /* GT3: u0v0 cba | u1v1 tsb | u2v2 pad | n0 v0 | n1 v1 | n2 v2 */
                for (c = 0; c < 3; c++)
                {
                    uv[c][0] = b[c * 4 + 0];
                    uv[c][1] = b[c * 4 + 1];
                    n[c]     = SrRd16(b + 12 + c * 4);
                    v[c]     = SrRd16(b + 14 + c * 4);
                }
                cba = SrRd16(b + 2);
                tsb = SrRd16(b + 6);
                if (sr_tri_fill(&out->tris[nTri], v, n, (const uint8_t(*)[2])uv, cba, tsb, mode, NULL, nVert, nNorm))
                    nTri++;
                else
                    badIdx++;
                break;

            case 0x3C: /* GT4: u0v0 cba | u1v1 tsb | u2v2 pad | u3v3 pad | n0 v0 .. n3 v3 */
            {
                static const int split[2][3] = { { 0, 1, 2 }, { 1, 3, 2 } };
                int              s;
                for (c = 0; c < 4; c++)
                {
                    uv[c][0] = b[c * 4 + 0];
                    uv[c][1] = b[c * 4 + 1];
                    n[c]     = SrRd16(b + 16 + c * 4);
                    v[c]     = SrRd16(b + 18 + c * 4);
                }
                cba = SrRd16(b + 2);
                tsb = SrRd16(b + 6);
                for (s = 0; s < 2; s++)
                {
                    for (c = 0; c < 3; c++)
                    {
                        tv[c]     = v[split[s][c]];
                        tn[c]     = n[split[s][c]];
                        tuv[c][0] = uv[split[s][c]][0];
                        tuv[c][1] = uv[split[s][c]][1];
                    }
                    /* SrTri only knows triangle kinds, so a split quad is
                     * tagged as the GT3 it now is (keeping ABE). */
                    if (sr_tri_fill(&out->tris[nTri], tv, tn, (const uint8_t(*)[2])tuv, cba, tsb,
                                    (uint8_t)(0x34 | (mode & 0x02)), NULL, nVert, nNorm))
                        nTri++;
                    else
                        badIdx++;
                }
                break;
            }

            case 0x24: /* FT3: u0v0 cba | u1v1 tsb | u2v2 pad | n0 v0 | v1 v2; one facet normal */
                for (c = 0; c < 3; c++)
                {
                    uv[c][0] = b[c * 4 + 0];
                    uv[c][1] = b[c * 4 + 1];
                }
                n[0] = n[1] = n[2] = SrRd16(b + 12);
                v[0] = SrRd16(b + 14);
                v[1] = SrRd16(b + 16);
                v[2] = SrRd16(b + 18);
                cba  = SrRd16(b + 2);
                tsb  = SrRd16(b + 6);
                if (sr_tri_fill(&out->tris[nTri], v, n, (const uint8_t(*)[2])uv, cba, tsb, mode, NULL, nVert, nNorm))
                    nTri++;
                else
                    badIdx++;
                break;

            case 0x30: /* G3: r g b mode | n0 v0 | n1 v1 | n2 v2 */
                rgb[0] = b[0];
                rgb[1] = b[1];
                rgb[2] = b[2];
                for (c = 0; c < 3; c++)
                {
                    n[c] = SrRd16(b + 4 + c * 4);
                    v[c] = SrRd16(b + 6 + c * 4);
                }
                if (sr_tri_fill(&out->tris[nTri], v, n, (const uint8_t(*)[2])uv, 0, 0, mode, rgb, nVert, nNorm))
                    nTri++;
                else
                    badIdx++;
                break;
        }
    }
    out->nTri = (uint16_t)nTri;

    if (unknown > 0 || badIdx > 0)
        SH_DBG("[SR] re1data: TMD object %d: skipped %d unsupported primitive(s), %d with bad indices", objIdx,
               unknown, badIdx);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* EMR + EDD banks                                                            */
/* ------------------------------------------------------------------------- */

/* Validates an (EMR, EDD) pair the way Joint_move (0x0048b700) will read it:
 * every motion's sequence and every referenced frame record must lie inside
 * the file, so jill can index them without further checks against garbage.
 * parent/relPos are filled when non-NULL (SR_JOINTS entries). */
static int sr_parse_bank(const uint8_t* file, size_t size, size_t emrOff, size_t eddOff, SrBank* out,
                         int8_t* parent, int16_t (*relPos)[3], const char* what)
{
    const uint8_t* emr;
    unsigned       arm, fb, nj, stride, firstOff;
    size_t         framesStart;
    int            j, m;

    memset(out, 0, sizeof(*out));
    if (emrOff + 8 > size || eddOff + 4 > size)
    {
        SH_DBG("[SR] re1data: %s bank offsets out of bounds", what);
        return 0;
    }
    emr    = file + emrOff;
    arm    = SrRd16(emr + 0);
    fb     = SrRd16(emr + 2) & ~3u;
    nj     = SrRd16(emr + 4) & 0xFF; /* Entity_SetJoints reads the low byte */
    stride = SrRd16(emr + 6);

    framesStart = emrOff + fb;
    if (nj == 0 || nj > SR_JOINTS || stride < 12 + nj * 6 || framesStart > eddOff ||
        emrOff + 8 + (size_t)nj * 6 > size || emrOff + arm + (size_t)nj * 4 > size)
    {
        SH_DBG("[SR] re1data: %s bank header invalid (joints %u stride %u frame_base %u)", what, nj, stride, fb);
        return 0;
    }

    out->emr         = emr;
    out->emrSize     = size - emrOff;
    out->edd         = file + eddOff;
    out->eddSize     = size - eddOff;
    out->jointCount  = (int)nj;
    out->frameStride = (int)stride;
    out->frameCount  = (int)((eddOff - framesStart) / stride);

    firstOff         = SrRd16(out->edd + 2) & ~3u;
    out->motionCount = (int)(firstOff / 4);
    if (out->motionCount <= 0 || (size_t)out->motionCount * 4 > out->eddSize)
    {
        SH_DBG("[SR] re1data: %s motion table invalid", what);
        return 0;
    }
    for (m = 0; m < out->motionCount; m++)
    {
        unsigned count = SrRd16(out->edd + m * 4);
        unsigned off   = SrRd16(out->edd + m * 4 + 2) & ~3u;
        unsigned s;
        if ((size_t)off + (size_t)count * 4 > out->eddSize)
        {
            SH_DBG("[SR] re1data: %s motion %d sequence out of bounds", what, m);
            return 0;
        }
        for (s = 0; s < count; s++)
        {
            unsigned fidx = SrRd16(out->edd + off + s * 4);
            if ((size_t)fb + ((size_t)fidx + 1) * stride > out->emrSize)
            {
                SH_DBG("[SR] re1data: %s motion %d frame %u outside the file", what, m, fidx);
                return 0;
            }
            if ((int)fidx >= out->frameCount)
                SH_DBG("[SR] re1data: unexpected %s motion %d frame %u >= frame count %d", what, m, fidx,
                       out->frameCount);
        }
    }

    if (relPos != NULL)
    {
        for (j = 0; j < (int)nj; j++)
        {
            relPos[j][0] = SrRdS16(emr + 8 + j * 6 + 0);
            relPos[j][1] = SrRdS16(emr + 8 + j * 6 + 2);
            relPos[j][2] = SrRdS16(emr + 8 + j * 6 + 4);
        }
    }
    if (parent != NULL)
    {
        /* The EMR stores a children list per joint, not parents. */
        for (j = 0; j < SR_JOINTS; j++)
            parent[j] = -1;
        for (j = 0; j < (int)nj; j++)
        {
            unsigned cnt = SrRd16(emr + arm + j * 4);
            unsigned off = SrRd16(emr + arm + j * 4 + 2);
            unsigned c;
            if (emrOff + arm + (size_t)off + cnt > size)
            {
                SH_DBG("[SR] re1data: %s children of joint %d out of bounds", what, j);
                return 0;
            }
            for (c = 0; c < cnt; c++)
            {
                unsigned child = emr[arm + off + c];
                if (child >= nj)
                {
                    SH_DBG("[SR] re1data: %s joint %d has invalid child %u", what, j, child);
                    return 0;
                }
                parent[child] = (int8_t)j;
            }
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* EMD / EMW                                                                  */
/* ------------------------------------------------------------------------- */

void SrData_FreeEmd(SrEmd* e)
{
    int i;
    if (e == NULL)
        return;
    for (i = 0; i < SR_MESHES; i++)
        SrData_FreeMesh(&e->mesh[i]);
    free(e->file);
    memset(e, 0, sizeof(*e));
}

void SrData_FreeEmw(SrEmw* w)
{
    if (w == NULL)
        return;
    SrData_FreeMesh(&w->hand);
    free(w->file);
    memset(w, 0, sizeof(*w));
}

/* LoadEntityEMD (0x00462370). */
int SrData_LoadEmd(const char* rel, SrEmd* out)
{
    size_t   size = 0, dirOff;
    uint8_t* file;
    uint32_t dir[5];
    uint32_t nobj;
    int      i;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    file = SrData_Slurp(rel, &size);
    if (file == NULL)
        return 0;
    out->file     = file;
    out->fileSize = size;

    if (size < 20)
        goto bad;
    dirOff = (size & ~(size_t)3) - 20;
    for (i = 0; i < 5; i++)
    {
        dir[i] = SrRd32(file + dirOff + i * 4) & ~3u;
        if (dir[i] >= dirOff)
            goto bad;
    }

    /* dir[0] == 0 means no damage bank; dir[1] == 0 is NOT absent, it puts
     * the BODY EMR at the file start (CHAR11). */
    if (dir[0] != 0)
    {
        if (!sr_parse_bank(file, dirOff, 0, dir[0], &out->damage, NULL, NULL, "DAMAGE"))
            goto bad;
    }
    if (!sr_parse_bank(file, dirOff, dir[1], dir[2], &out->body, out->parent, out->relPos, "BODY"))
        goto bad;
    out->jointCount = out->body.jointCount;
    /* Bank sizes were bounded by the directory; widen them back to the file
     * end so emrSize/eddSize match the sr.h contract. */
    out->body.emrSize = size - dir[1];
    out->body.eddSize = size - dir[2];
    if (out->damage.emr != NULL)
    {
        out->damage.emrSize = size;
        out->damage.eddSize = size - dir[0];
    }

    if (dir[3] + 12 > dirOff)
        goto bad;
    nobj = SrRd32(file + dir[3] + 8);
    out->meshCount = (nobj > SR_MESHES) ? SR_MESHES : (int)nobj;
    if (nobj > SR_MESHES)
        SH_DBG("[SR] re1data: unexpected %s has %u TMD objects, using %d", rel, (unsigned)nobj, SR_MESHES);
    for (i = 0; i < out->meshCount; i++)
    {
        if (!SrData_ParseTmd(file + dir[3], dirOff - dir[3], i, &out->mesh[i]))
            goto bad;
    }

    out->tim     = file + dir[4];
    out->timSize = dirOff - dir[4];
    return 1;

bad:
    SH_DBG("[SR] re1data: %s is not a valid EMD", rel);
    SrData_FreeEmd(out);
    return 0;
}

/* LoadEquippedWeaponAnimation (0x00462620): WEAPON EMR at file+0, dir[0] EDD,
 * dir[1] a one-object TMD that replaces joint 14. */
int SrData_LoadEmw(const char* rel, int reWeaponId, SrEmw* out)
{
    size_t   size = 0, dirOff;
    uint8_t* file;
    uint32_t dir[2];

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    file = SrData_Slurp(rel, &size);
    if (file == NULL)
        return 0;
    out->file       = file;
    out->fileSize   = size;
    out->reWeaponId = reWeaponId;

    if (size < 8)
        goto bad;
    dirOff = (size & ~(size_t)3) - 8;
    dir[0] = SrRd32(file + dirOff + 0) & ~3u;
    dir[1] = SrRd32(file + dirOff + 4) & ~3u;
    if (dir[0] >= dirOff || dir[1] >= dirOff)
        goto bad;

    if (!sr_parse_bank(file, dirOff, 0, dir[0], &out->bank, NULL, NULL, rel))
        goto bad;
    out->bank.emrSize = size;
    out->bank.eddSize = size - dir[0];
    if (!SrData_ParseTmd(file + dir[1], dirOff - dir[1], 0, &out->hand))
        goto bad;
    return 1;

bad:
    SH_DBG("[SR] re1data: %s is not a valid EMW", rel);
    SrData_FreeEmw(out);
    return 0;
}

const SrEmw* SrData_Weapon(int reWeaponId)
{
    if (reWeaponId < 0 || reWeaponId >= SR_WEAPON_IDS)
        return NULL;
    if (s_weaponState[reWeaponId] == 0)
    {
        s_weaponState[reWeaponId] = SrData_LoadEmw(s_weaponFile[reWeaponId], reWeaponId, &s_weapon[reWeaponId]) ? 1 : 2;
        if (s_weaponState[reWeaponId] == 2)
            SH_DBG("[SR] re1data: weapon %d (%s) unavailable", reWeaponId, s_weaponFile[reWeaponId]);
    }
    return (s_weaponState[reWeaponId] == 1) ? &s_weapon[reWeaponId] : NULL;
}

/* ------------------------------------------------------------------------- */
/* Jill + self-check                                                          */
/* ------------------------------------------------------------------------- */

static int sr_check_int(const char* what, int got, int want)
{
    if (got != want)
    {
        SH_DBG("[SR] re1data: unexpected %s = %d (expected %d)", what, got, want);
        return 0;
    }
    return 1;
}

/* Oracle numbers measured from the GOG USA files (recon_re1_formats 1-4).
 * A different release (another language, a patched EMD) may differ
 * harmlessly, so mismatches only log. */
static void sr_selfcheck_jill(void)
{
    static const int8_t kParent[SR_JOINTS] = { -1, 0, 0, 2, 3, 4, 2, 6, 7, 0, 9, 10, 0, 12, 13 };
    const SrEmd*        e     = &g_SrJillEmd;
    int                 ok    = 1;
    int                 tris  = 0;
    int                 non34 = 0;
    int                 i, k;
    SrTimInfo           ti;
    const SrEmw*        w;

    for (i = 0; i < e->meshCount; i++)
    {
        tris += e->mesh[i].nTri;
        for (k = 0; k < e->mesh[i].nTri; k++)
            non34 += (e->mesh[i].tris[k].mode != 0x34);
    }
    ok &= sr_check_int("CHAR11 TMD objects", e->meshCount, 16);
    ok &= sr_check_int("CHAR11 triangles", tris, 685);
    ok &= sr_check_int("CHAR11 non-GT3 triangles", non34, 0);
    ok &= sr_check_int("CHAR11 BODY motions", e->body.motionCount, 35);
    ok &= sr_check_int("CHAR11 BODY frames", e->body.frameCount, 123);
    ok &= sr_check_int("CHAR11 joints", e->jointCount, 15);
    ok &= sr_check_int("CHAR11 frame stride", e->body.frameStride, 104);
    ok &= sr_check_int("CHAR11 damage bank present", e->damage.emr != NULL, 0);
    for (i = 0; i < SR_JOINTS; i++)
    {
        if (e->parent[i] != kParent[i])
        {
            SH_DBG("[SR] re1data: unexpected CHAR11 parent[%d] = %d (expected %d)", i, e->parent[i], kParent[i]);
            ok = 0;
        }
    }
    ok &= sr_check_int("CHAR11 TIM offset", (int)(e->tim - e->file), 0xb514);
    if (SrData__TimParse(e->tim, e->timSize, &ti))
    {
        ok &= sr_check_int("CHAR11 TIM bpp", ti.bpp, 8);
        ok &= sr_check_int("CHAR11 TIM width", ti.texW, 256);
        ok &= sr_check_int("CHAR11 TIM height", ti.imgH, 256);
        ok &= sr_check_int("CHAR11 TIM CLUT width", ti.clutW, 256);
        ok &= sr_check_int("CHAR11 TIM CLUT rows", ti.clutH, 2);
    }
    else
    {
        SH_DBG("[SR] re1data: unexpected CHAR11 skin is not a valid TIM");
        ok = 0;
    }

    if ((w = SrData_Weapon(SR_WPN_NONE)) != NULL)
    {
        ok &= sr_check_int("W10 motions", w->bank.motionCount, 5);
        ok &= sr_check_int("W10 frames", w->bank.frameCount, 118);
    }
    if ((w = SrData_Weapon(SR_WPN_BERETTA)) != NULL)
    {
        ok &= sr_check_int("W12 motions", w->bank.motionCount, 15);
        ok &= sr_check_int("W12 frames", w->bank.frameCount, 218);
        ok &= sr_check_int("W12 mesh verts", w->hand.nVert, 27);
        ok &= sr_check_int("W12 mesh tris", w->hand.nTri, 46);
    }
    if ((w = SrData_Weapon(SR_WPN_SHOTGUN)) != NULL)
    {
        ok &= sr_check_int("W13 motions", w->bank.motionCount, 15);
        ok &= sr_check_int("W13 frames", w->bank.frameCount, 239);
        ok &= sr_check_int("W13 mesh verts", w->hand.nVert, 41);
        ok &= sr_check_int("W13 mesh tris", w->hand.nTri, 70);
    }

    SH_DBG("[SR] re1data: CHAR11 %d objects / %d tris, BODY %d motions %d frames, joints %d stride %d; self-check %s",
           e->meshCount, tris, e->body.motionCount, e->body.frameCount, e->jointCount, e->body.frameStride,
           ok ? "ok" : "MISMATCH");
}

int SrData_LoadJill(void)
{
    if (g_SrJillEmd.file == NULL && !SrData_LoadEmd("Enemy/CHAR11.EMD", &g_SrJillEmd))
        return 0;
    if (g_SrJillEmd.jointCount != SR_JOINTS || g_SrJillEmd.meshCount < SR_JOINTS)
    {
        /* Joint_move and the rig index 15 joints/meshes unconditionally. */
        SH_DBG("[SR] re1data: CHAR11 has %d joints / %d meshes, need %d", g_SrJillEmd.jointCount,
               g_SrJillEmd.meshCount, SR_JOINTS);
        SrData_FreeEmd(&g_SrJillEmd);
        return 0;
    }
    if (SrData_Weapon(SR_WPN_NONE) == NULL || SrData_Weapon(SR_WPN_BERETTA) == NULL ||
        SrData_Weapon(SR_WPN_SHOTGUN) == NULL)
        return 0;
    sr_selfcheck_jill();
    return 1;
}

void SrData_Shutdown(void)
{
    int i;
    SrData_FreeEmd(&g_SrJillEmd);
    for (i = 0; i < SR_WEAPON_IDS; i++)
    {
        if (s_weaponState[i] == 1)
            SrData_FreeEmw(&s_weapon[i]);
        s_weaponState[i] = 0;
    }
}

/* ------------------------------------------------------------------------- */
/* IVM (Item_m2/I##V.IVM)                                                     */
/* ------------------------------------------------------------------------- */

void SrData_FreeIvm(SrIvm* ivm)
{
    int i;
    if (ivm == NULL)
        return;
    SrData_FreeImage(&ivm->tex);
    for (i = 0; i < 2; i++)
        SrData_FreeMesh(&ivm->mesh[i]);
    memset(ivm, 0, sizeof(*ivm));
}

/* MainMenu.cpp FUN_00484420: the TMD starts right after the TIM
 * (8 + clut.len + image.len). */
int SrData_LoadIvm(const char* rel, SrIvm* out)
{
    size_t    size = 0;
    uint8_t*  file;
    SrTimInfo ti;
    uint32_t  nobj;
    int       i;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    file = SrData_Slurp(rel, &size);
    if (file == NULL)
        return 0;

    if (!SrData__TimParse(file, size, &ti) || ti.end + 12 > size)
        goto bad;
    if (!SrData_DecodeTim(file, ti.end, 0, &out->tex))
        goto bad;
    nobj = SrRd32(file + ti.end + 8);
    if (nobj == 0)
        goto bad;
    if (nobj > 2)
        SH_DBG("[SR] re1data: unexpected %s has %u TMD objects, using 2", rel, (unsigned)nobj);
    out->meshCount = (nobj > 2) ? 2 : (int)nobj;
    for (i = 0; i < out->meshCount; i++)
    {
        if (!SrData_ParseTmd(file + ti.end, size - ti.end, i, &out->mesh[i]))
            goto bad;
    }
    free(file);
    return 1;

bad:
    SH_DBG("[SR] re1data: %s is not a valid IVM", rel);
    free(file);
    SrData_FreeIvm(out);
    return 0;
}
