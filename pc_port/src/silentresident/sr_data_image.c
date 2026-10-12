/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident re1data: RE1 TIM / PIX / icon-sheet decoding to RGBA8 for
 * the GL overlay (ui) and the hires-pool skin (jill). Layouts per
 * recon_re1_formats sections 4 and 7. */

#include <stdlib.h>
#include <string.h>

#include "sh_log.h"
#include "sr_data_internal.h"

#define SR_TIM_MAGIC   0x10
#define SR_ICON_W      40
#define SR_ICON_H      30
#define SR_ICON_BYTES  (SR_ICON_W * SR_ICON_H)

void SrData__Bgr555(uint16_t c, uint8_t* out)
{
    int r5 = c & 0x1F;
    int g5 = (c >> 5) & 0x1F;
    int b5 = (c >> 10) & 0x1F;

    out[0] = (uint8_t)((r5 << 3) | (r5 >> 2));
    out[1] = (uint8_t)((g5 << 3) | (g5 >> 2));
    out[2] = (uint8_t)((b5 << 3) | (b5 >> 2));
    /* STP only selects blending on PSX; 0x0000 alone is "don't draw". */
    out[3] = (c == 0) ? 0 : 255;
}

int SrData__TimParse(const uint8_t* data, size_t size, SrTimInfo* out)
{
    size_t   q;
    uint32_t flags;
    uint32_t len;

    memset(out, 0, sizeof(*out));
    if (data == NULL || size < 8 + 12 || SrRd32(data) != SR_TIM_MAGIC)
        return 0;

    flags       = SrRd32(data + 4);
    out->pmode  = (int)(flags & 3);
    out->bpp    = (out->pmode == 0) ? 4 : (out->pmode == 1) ? 8 : (out->pmode == 2) ? 16 : 24;
    out->hasClut = (flags & 8) != 0;
    q = 8;

    if (out->hasClut)
    {
        len = SrRd32(data + q);
        if (len < 12 || len > size - q)
            return 0;
        out->clutW    = SrRd16(data + q + 8);
        out->clutH    = SrRd16(data + q + 10);
        out->clutData = q + 12;
        if ((size_t)out->clutW * (size_t)out->clutH * 2 > (size_t)len - 12)
            return 0;
        q += len;
    }

    if (q + 12 > size)
        return 0;
    len = SrRd32(data + q);
    if (len < 12 || len > size - q)
        return 0;
    out->imgW16  = SrRd16(data + q + 8);
    out->imgH    = SrRd16(data + q + 10);
    out->imgData = q + 12;
    if ((size_t)out->imgW16 * (size_t)out->imgH * 2 > (size_t)len - 12)
        return 0;
    out->end = q + len;

    switch (out->pmode)
    {
        case 0:  out->texW = out->imgW16 * 4; break;
        case 1:  out->texW = out->imgW16 * 2; break;
        case 2:  out->texW = out->imgW16; break;
        default: out->texW = (out->imgW16 * 2) / 3; break;
    }
    return 1;
}

void SrData_FreeImage(SrImage* img)
{
    if (img == NULL)
        return;
    free(img->rgba);
    img->rgba = NULL;
    img->w = img->h = 0;
}

/* Picks the palette row, clamping like hires_override's decoder so a wrong
 * row still produces a visible (if miscoloured) image instead of nothing. */
static int sr_clut_row(const SrTimInfo* ti, int clutRow, const char* what)
{
    if (clutRow < 0 || clutRow >= ti->clutH)
    {
        int clamped = (clutRow < 0) ? 0 : ti->clutH - 1;
        SH_DBG("[SR] re1data: %s CLUT row %d out of range (0..%d), using %d", what, clutRow, ti->clutH - 1,
               clamped);
        return clamped;
    }
    return clutRow;
}

int SrData_DecodeTim(const uint8_t* data, size_t size, int clutRow, SrImage* out)
{
    SrTimInfo      ti;
    const uint8_t* img;
    const uint8_t* pal = NULL;
    int            palN = 0;
    int            x, y;
    size_t         rowBytes;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    if (!SrData__TimParse(data, size, &ti))
    {
        SH_DBG("[SR] re1data: not a valid TIM (%u bytes)", (unsigned)size);
        return 0;
    }
    if (ti.texW <= 0 || ti.imgH <= 0)
        return 0;

    if (ti.pmode <= 1)
    {
        if (!ti.hasClut || ti.clutW <= 0 || ti.clutH <= 0)
        {
            SH_DBG("[SR] re1data: %dbpp TIM without a CLUT block", ti.bpp);
            return 0;
        }
        clutRow = sr_clut_row(&ti, clutRow, "TIM");
        pal     = data + ti.clutData + (size_t)clutRow * (size_t)ti.clutW * 2;
        palN    = ti.clutW;
    }

    out->rgba = (uint8_t*)malloc((size_t)ti.texW * (size_t)ti.imgH * 4);
    if (out->rgba == NULL)
        return 0;
    out->w = ti.texW;
    out->h = ti.imgH;

    img      = data + ti.imgData;
    rowBytes = (size_t)ti.imgW16 * 2;
    for (y = 0; y < ti.imgH; y++)
    {
        const uint8_t* row = img + (size_t)y * rowBytes;
        uint8_t*       dst = out->rgba + (size_t)y * (size_t)ti.texW * 4;

        for (x = 0; x < ti.texW; x++, dst += 4)
        {
            int idx;
            switch (ti.pmode)
            {
                case 0:
                    /* PSX 4bpp packs the left texel in the low nibble. */
                    idx = (row[x >> 1] >> ((x & 1) * 4)) & 0xF;
                    SrData__Bgr555(idx < palN ? SrRd16(pal + idx * 2) : 0, dst);
                    break;
                case 1:
                    idx = row[x];
                    SrData__Bgr555(idx < palN ? SrRd16(pal + idx * 2) : 0, dst);
                    break;
                case 2:
                    SrData__Bgr555(SrRd16(row + (size_t)x * 2), dst);
                    break;
                default:
                    dst[0] = row[(size_t)x * 3 + 0];
                    dst[1] = row[(size_t)x * 3 + 1];
                    dst[2] = row[(size_t)x * 3 + 2];
                    dst[3] = 255;
                    break;
            }
        }
    }
    return 1;
}

int SrData_LoadTim(const char* rel, int clutRow, SrImage* out)
{
    size_t   size = 0;
    uint8_t* data;
    int      ok;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    data = SrData_Slurp(rel, &size);
    if (data == NULL)
        return 0;
    ok = SrData_DecodeTim(data, size, clutRow, out);
    if (!ok)
        SH_DBG("[SR] re1data: failed to decode %s", rel);
    free(data);
    return ok;
}

int SrData_LoadPix16(const char* rel, int w, int h, SrImage* out)
{
    size_t   size = 0;
    uint8_t* data;
    size_t   i, n;

    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));
    if (w <= 0 || h <= 0)
        return 0;
    data = SrData_Slurp(rel, &size);
    if (data == NULL)
        return 0;
    n = (size_t)w * (size_t)h;
    if (size < n * 2)
    {
        SH_DBG("[SR] re1data: %s is %u bytes, expected %u for %dx%d", rel, (unsigned)size, (unsigned)(n * 2), w,
               h);
        free(data);
        return 0;
    }
    out->rgba = (uint8_t*)malloc(n * 4);
    if (out->rgba == NULL)
    {
        free(data);
        return 0;
    }
    out->w = w;
    out->h = h;
    /* display_image (Rendering.cpp:1008, 0x00470770) draws PIX with no colour
     * key and widens each channel as c*255/31, so the leading 0x8000 words are
     * opaque black, not holes. */
    for (i = 0; i < n; i++)
    {
        uint16_t c = SrRd16(data + i * 2);
        out->rgba[i * 4 + 0] = (uint8_t)(((c >> 0) & 0x1F) * 255 / 31);
        out->rgba[i * 4 + 1] = (uint8_t)(((c >> 5) & 0x1F) * 255 / 31);
        out->rgba[i * 4 + 2] = (uint8_t)(((c >> 10) & 0x1F) * 255 / 31);
        out->rgba[i * 4 + 3] = 255;
    }
    free(data);
    return 1;
}

int SrData_LoadIconSheet(const char* pixRel, const char* clutTimRel, int clutRow, SrImage* out, int* outCount)
{
    size_t         pixSize = 0, timSize = 0;
    uint8_t*       pix     = NULL;
    uint8_t*       tim     = NULL;
    SrTimInfo      ti;
    const uint8_t* pal;
    int            count, i;
    size_t         n;

    if (outCount != NULL)
        *outCount = 0;
    if (out == NULL)
        return 0;
    memset(out, 0, sizeof(*out));

    pix = SrData_Slurp(pixRel, &pixSize);
    tim = SrData_Slurp(clutTimRel, &timSize);
    if (pix == NULL || tim == NULL)
        goto fail;
    if (!SrData__TimParse(tim, timSize, &ti) || !ti.hasClut || ti.clutW <= 0 || ti.clutH <= 0)
    {
        SH_DBG("[SR] re1data: %s has no usable CLUT for %s", clutTimRel, pixRel);
        goto fail;
    }
    count = (int)(pixSize / SR_ICON_BYTES);
    if (count <= 0)
    {
        SH_DBG("[SR] re1data: %s too small for one %dx%d icon", pixRel, SR_ICON_W, SR_ICON_H);
        goto fail;
    }
    clutRow = sr_clut_row(&ti, clutRow, clutTimRel);
    pal     = tim + ti.clutData + (size_t)clutRow * (size_t)ti.clutW * 2;

    /* Icons are stored back to back (LoadItemImage 0x00443000 uploads icon i
     * from buf + i*1200), so stacking them vertically is a straight copy and
     * icon i is the 40x30 block at y = 30*i. */
    n         = (size_t)count * SR_ICON_BYTES;
    out->rgba = (uint8_t*)malloc(n * 4);
    if (out->rgba == NULL)
        goto fail;
    out->w = SR_ICON_W;
    out->h = SR_ICON_H * count;
    for (i = 0; i < (int)n; i++)
    {
        int idx = pix[i];
        SrData__Bgr555(idx < ti.clutW ? SrRd16(pal + idx * 2) : 0, out->rgba + (size_t)i * 4);
        if (idx == 0)
            out->rgba[(size_t)i * 4 + 3] = 0;
    }
    if (outCount != NULL)
        *outCount = count;
    free(pix);
    free(tim);
    return 1;

fail:
    free(pix);
    free(tim);
    return 0;
}
