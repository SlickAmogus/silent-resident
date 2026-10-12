/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sr_ui_status.c - draws the RE1 status screen, item box, ECG / heal sweep,
 * prompts over the status layer and the typewriter screen from g_SrMenu /
 * g_SrInv (owned and stepped by the items module).
 *
 * Every table is the decomp's (MenuData.cpp g_MenuFrameDataBlock + ekg_wave_NN,
 * MainMenu.cpp s_itembox*), expanded exactly as Resident-Duke
 * tools/re1_ui_assets.py does; draw order and rules follow Duke's
 * overlay.con re_ov_status / re_ov_box / re_ov_typewriter, which were checked
 * against the running game. Coordinates are native 320x240 RE pixels.
 */

#include <string.h>

#include "sr.h"
#include "sr_ui_internal.h"

/* ------------------------------------------------------------------ */
/* Tables                                                              */
/* ------------------------------------------------------------------ */

typedef struct
{
    int16_t x, y, w, h, u, v;
    uint8_t flags;
} SrUiPart;

/* g_MenuFrameDataBlock expanded: depth 21 records (offsets 252..0) then the
 * depth 20 run-length runs (312..368, 496..622). Drawn in this order. */
static const SrUiPart kFrame[] = {
    { 120, 216, 200,  16,   0, 168, 0 },
    {   0, 216, 120,  16,   0, 136, 0 },
    { 192, 182, 128,   2,   0, 166, 0 },
    {   0, 182, 192,   2,   0, 166, 0 },
    { 304, 176,   8,   8, 144,  80, 0 },
    { 208, 176,   8,   8, 136,  80, 0 },
    { 300, 176,   4,   8, 124, 128, 0 },
    { 216, 176,   4,   8, 104, 128, 0 },
    { 208, 146,   8,  30, 184,  46, 0 },
    { 204,  48, 104,   4,   0, 132, 0 },
    { 204,  12, 104,   4,   0, 128, 0 },
    { 148, 142,  60,  38, 132, 186, 0 },
    {   8, 140, 128,  40,   0, 184, 0 },
    {  32,  12, 160,  12,   0, 152, 0 },
    { 192,  20,   8, 112, 176,   0, 0 },
    {   8,  20,  24, 112, 152,   0, 0 },
    {  16, 132,  16,   8,  64, 120, 0 },
    {  16,  12,  16,   8,  48, 120, 0 },
    { 192, 132,   8,   8,  96, 120, 0 },
    { 192,  12,   8,   8,  96, 112, 0 },
    {   8, 132,   8,   8,  88, 120, 0 },
    {   8,  12,   8,   8,  80, 120, 0 },
    { 220, 176,  16,   8, 108, 128, 0 },
    { 236, 176,  16,   8, 108, 128, 0 },
    { 252, 176,  16,   8, 108, 128, 0 },
    { 268, 176,  16,   8, 108, 128, 0 },
    { 284, 176,  16,   8, 108, 128, 0 },
    { 304,  16,   4,  16, 124, 136, 0 },
    { 304,  32,   4,  16, 124, 136, 0 },
    { 204,  16,   4,  16, 120, 136, 0 },
    { 204,  32,   4,  16, 120, 136, 0 },
    {  32, 128, 160,  12,   0, 152, SRUI_FLIPH },
    { 304,  56,   8,  15,  96,  96, 0 },
    { 304,  71,   8,  15,  96,  96, 0 },
    { 304,  86,   8,  15,  96,  96, 0 },
    { 304, 101,   8,  15,  96,  96, 0 },
    { 304, 116,   8,  15,  96,  96, 0 },
    { 304, 131,   8,  15,  96,  96, 0 },
    { 304, 146,   8,  15,  96,  96, 0 },
    { 304, 161,   8,  15,  96,  96, 0 },
    { 300,  56,   4,  30, 124,  96, 0 },
    { 300,  86,   4,  30, 124,  96, 0 },
    { 300, 116,   4,  30, 124,  96, 0 },
    { 300, 146,   4,  30, 124,  96, 0 },
    { 216,  56,   4,  30, 104,  96, 0 },
    { 216,  86,   4,  30, 104,  96, 0 },
    { 216, 116,   4,  30, 104,  96, 0 },
    { 216, 146,   4,  30, 104,  96, 0 },
    { 208,  56,   8,  15, 184,  40, 0 },
    { 208,  71,   8,  15, 184,  40, 0 },
    { 208,  86,   8,  15, 184,  40, 0 },
    { 208, 101,   8,  15, 184,  40, 0 },
    { 208, 116,   8,  15, 184,  40, 0 },
    { 208, 131,   8,  15, 184,  40, 0 },
    { 304,  48,   8,   8, 128,  80, 0 },
    { 300,  48,   4,   8, 124,  88, 0 },
    { 220,  48,  16,   8, 108,  88, 0 },
    { 236,  48,  16,   8, 108,  88, 0 },
    { 252,  48,  16,   8, 108,  88, 0 },
    { 268,  48,  16,   8, 108,  88, 0 },
    { 284,  48,  16,   8, 108,  88, 0 },
    { 216,  48,   4,   8, 104,  88, 0 },
    { 208,  48,   8,   8,  96,  88, 0 },
};

/* Tabs MAP FILE RADIO EXIT, then item slots 0..7 (block offset 656). */
static const int16_t kSlotPos[12][2] = {
    { 208, 16 }, { 256, 16 }, { 208, 32 }, { 256, 32 },
    { 220, 56 }, { 260, 56 }, { 220, 86 }, { 260, 86 },
    { 220, 116 }, { 260, 116 }, { 220, 146 }, { 260, 146 },
};

/* Tab art (block offsets 264..300); RADIO is drawn as the disabled crop (0,64)
 * because the radio is not part of this slice (Duke does the same). */
static const int16_t kTabUv[4][2] = { { 0, 0 }, { 0, 32 }, { 0, 64 }, { 0, 48 } };

/* s_itemboxFramePartsC then s_itemboxFramePartsA, each walked backwards like
 * load_main_menu_frame_part_tex_area (0x00464560). */
static const SrUiPart kBoxParts[8] = {
    { 175, 64, 8, 18, 8, 48, 0 },
    { 175, 32, 8, 32, 0, 48, 0 },
    { 41, 34, 128, 46, 0, 1, 0 },
    { 91, 87, 42, 32, 16, 48, 0 },
    { 175, 83, 8, 7, 72, 64, 0 },
    { 175, 24, 8, 7, 72, 56, 0 },
    { 41, 80, 128, 1, 0, 47, 0 },
    { 41, 33, 128, 1, 0, 0, 0 },
};

/* s_itemboxMaskRects (0x004d4498): opaque black, clip the sliding names. */
static const int16_t kBoxMasks[5][4] = {
    { 42, 24, 126, 9 }, { 42, 81, 49, 15 }, { 91, 81, 42, 6 }, { 133, 81, 35, 15 }, { 92, 119, 40, 9 },
};

/* ekg_wave_NN records {X1, X0, Y1, slope}: x relative to 84, y to 162. */
static const int8_t kEcg00[][4] = { { 28, 47, 0, 0 }, { 27, 28, -1, 1 }, { 26, 27, -3, 2 }, { 25, 26, 0, -3 }, { 24, 25, 2, -2 }, { 23, 24, 1, 1 }, { 22, 23, -1, 2 }, { 21, 22, -4, 3 }, { 20, 21, 0, -4 }, { 19, 20, 2, -2 }, { 18, 19, 0, 2 }, { 0, 18, 0, 0 } };
static const int8_t kEcg01[][4] = { { 28, 47, 0, 0 }, { 27, 28, -1, 1 }, { 26, 27, -3, 2 }, { 24, 26, 1, -2 }, { 23, 24, 0, 1 }, { 21, 23, -4, 2 }, { 20, 21, -1, -3 }, { 19, 20, 1, 2 }, { 18, 19, 0, 1 }, { 0, 18, 0, 0 } };
static const int8_t kEcg02[][4] = { { 28, 47, 0, 0 }, { 27, 28, -2, 2 }, { 25, 27, 2, -2 }, { 24, 25, 1, 1 }, { 23, 24, -1, 2 }, { 22, 23, -4, 3 }, { 20, 22, 2, -3 }, { 19, 20, 0, 2 }, { 0, 19, 0, 0 } };
static const int8_t kEcg03[][4] = { { 28, 47, 0, 0 }, { 27, 28, -1, 1 }, { 26, 27, -3, 2 }, { 24, 26, 1, -2 }, { 23, 24, -1, 2 }, { 22, 23, -4, 3 }, { 21, 22, -1, -3 }, { 20, 21, 1, -2 }, { 19, 20, 0, 1 }, { 0, 19, 0, 0 } };
static const int8_t kEcg04[][4] = { { 29, 47, 0, 0 }, { 28, 29, -1, 1 }, { 27, 28, -3, 2 }, { 26, 27, 0, -3 }, { 25, 26, 2, -2 }, { 24, 25, 1, 1 }, { 23, 24, -1, 2 }, { 21, 23, -7, 3 }, { 20, 21, -3, -4 }, { 19, 20, 0, -3 }, { 18, 19, 2, -2 }, { 17, 18, 0, 2 }, { 0, 17, 0, 0 } };
static const int8_t kEcg05[][4] = { { 28, 47, 0, 0 }, { 27, 28, -1, 1 }, { 26, 27, -3, 2 }, { 24, 26, 1, -2 }, { 23, 24, -1, 2 }, { 21, 23, -7, 3 }, { 19, 21, 1, -4 }, { 18, 19, 0, 1 }, { 0, 18, 0, 0 } };
static const int8_t kEcg06[][4] = { { 29, 47, 0, 0 }, { 27, 29, -4, 2 }, { 25, 27, 2, -3 }, { 24, 25, 1, 1 }, { 23, 24, -1, 2 }, { 21, 23, -7, 3 }, { 18, 21, 2, -3 }, { 17, 18, 0, 2 }, { 0, 17, 0, 0 } };
static const int8_t kEcg07[][4] = { { 29, 47, 0, 0 }, { 28, 29, -1, 1 }, { 27, 28, -3, 2 }, { 25, 27, 1, -2 }, { 24, 25, -1, 2 }, { 22, 24, -7, 3 }, { 20, 22, -1, -3 }, { 19, 20, 1, -2 }, { 18, 19, 0, 1 }, { 0, 18, 0, 0 } };
static const int8_t kEcg08[][4] = { { 31, 47, 0, 0 }, { 29, 31, -4, 2 }, { 28, 29, -1, -3 }, { 26, 28, 3, -2 }, { 25, 26, 2, 1 }, { 21, 25, -10, 3 }, { 20, 21, -5, -5 }, { 18, 20, 3, -3 }, { 17, 18, 1, 2 }, { 16, 17, 0, 1 }, { 0, 16, 0, 0 } };
static const int8_t kEcg09[][4] = { { 31, 47, 0, 0 }, { 30, 31, -2, 2 }, { 29, 30, -5, 3 }, { 28, 29, -2, -3 }, { 26, 28, 2, -2 }, { 23, 26, -4, 2 }, { 21, 23, -10, 3 }, { 17, 21, 2, -3 }, { 16, 17, 0, 2 }, { 0, 16, 0, 0 } };
static const int8_t kEcg10[][4] = { { 31, 47, 0, 0 }, { 30, 31, -1, 1 }, { 29, 30, -2, 2 }, { 26, 29, 3, -2 }, { 25, 26, 2, 1 }, { 24, 25, 0, 2 }, { 21, 24, -9, 3 }, { 18, 21, 3, -4 }, { 17, 18, 1, 2 }, { 16, 17, 0, 1 }, { 0, 16, 0, 0 } };
static const int8_t kEcg11[][4] = { { 31, 47, 0, 0 }, { 29, 31, -2, 2 }, { 26, 29, 2, -2 }, { 25, 26, 1, 1 }, { 24, 25, -1, 2 }, { 21, 24, -10, 3 }, { 17, 21, 2, -3 }, { 16, 17, 0, 2 }, { 0, 16, 0, 0 } };
static const int8_t kEcg12[][4] = { { 32, 47, 0, 0 }, { 29, 32, -6, 2 }, { 26, 29, 3, -3 }, { 25, 26, 2, 1 }, { 21, 25, -14, 4 }, { 19, 21, -4, -5 }, { 18, 19, 0, -4 }, { 17, 18, 3, -3 }, { 16, 17, 1, 2 }, { 15, 16, 0, 1 }, { 0, 15, 0, 0 } };
static const int8_t kEcg13[][4] = { { 32, 47, 0, 0 }, { 30, 32, -6, 3 }, { 29, 30, -4, -2 }, { 26, 29, 2, -3 }, { 24, 26, -2, 2 }, { 21, 24, -14, 4 }, { 17, 21, 2, -4 }, { 16, 17, 0, 2 }, { 0, 16, 0, 0 } };
static const int8_t kEcg14[][4] = { { 31, 47, 0, 0 }, { 29, 31, -4, 2 }, { 27, 29, 0, -2 }, { 26, 27, 3, -3 }, { 25, 26, 2, 1 }, { 24, 25, -1, 3 }, { 21, 24, -13, 4 }, { 19, 21, -3, -5 }, { 17, 19, 3, -3 }, { 16, 17, 1, 2 }, { 15, 16, 0, 1 }, { 0, 15, 0, 0 } };
static const int8_t kEcg15[][4] = { { 32, 47, 0, 0 }, { 30, 32, -4, 2 }, { 27, 30, 2, -2 }, { 26, 27, 1, 1 }, { 21, 26, -14, 3 }, { 17, 21, 2, -4 }, { 16, 17, 0, 2 }, { 0, 16, 0, 0 } };
static const int8_t kEcg16[][4] = { { 38, 47, 0, 0 }, { 36, 38, -6, 3 }, { 34, 36, 4, -5 }, { 33, 34, 0, 4 }, { 30, 33, -15, 5 }, { 27, 30, 3, -6 }, { 26, 27, 1, 2 }, { 25, 26, 0, 1 }, { 22, 25, 0, 0 }, { 20, 22, -4, 2 }, { 18, 20, 4, -4 }, { 14, 18, -12, 4 }, { 11, 14, 3, -5 }, { 10, 11, 1, 2 }, { 9, 10, 0, 1 }, { 0, 9, 0, 0 } };
static const int8_t kEcg17[][4] = { { 38, 47, 0, 0 }, { 36, 38, -4, 2 }, { 34, 36, 4, -4 }, { 30, 34, -12, 4 }, { 27, 30, 3, -5 }, { 26, 27, 1, 2 }, { 25, 26, 0, 1 }, { 22, 25, 0, 0 }, { 20, 22, -6, 3 }, { 18, 20, 4, -5 }, { 17, 18, 0, 4 }, { 14, 17, -15, 5 }, { 11, 14, 3, -6 }, { 10, 11, 1, 2 }, { 9, 10, 0, 1 }, { 0, 9, 0, 0 } };
static const int8_t kEcg18[][4] = { { 37, 47, 0, 0 }, { 36, 37, -1, 1 }, { 34, 36, -7, 3 }, { 31, 34, 5, -4 }, { 27, 31, -15, 5 }, { 24, 27, 3, -6 }, { 23, 24, 0, 3 }, { 21, 23, 0, 0 }, { 20, 21, -2, 2 }, { 19, 20, -5, 3 }, { 17, 19, 3, -4 }, { 14, 17, -12, 5 }, { 11, 14, 3, -5 }, { 10, 11, 0, 3 }, { 0, 10, 0, 0 } };
static const int8_t kEcg19[][4] = { { 37, 47, 0, 0 }, { 36, 37, -2, 2 }, { 35, 36, -5, 3 }, { 33, 35, 3, -4 }, { 30, 33, -12, 5 }, { 27, 30, 3, -5 }, { 26, 27, 0, 3 }, { 24, 26, 0, 0 }, { 23, 24, -1, 1 }, { 21, 23, -7, 3 }, { 18, 21, 5, -4 }, { 14, 18, -15, 5 }, { 11, 14, 3, -6 }, { 10, 11, 0, 3 }, { 0, 10, 0, 0 } };

typedef struct
{
    const int8_t (*rec)[4];
    int n;
} SrUiWave;

#define WAVE(a) { a, (int)(sizeof(a) / sizeof(a[0])) }
static const SrUiWave kWaves[20] = {
    WAVE(kEcg00), WAVE(kEcg01), WAVE(kEcg02), WAVE(kEcg03), WAVE(kEcg04),
    WAVE(kEcg05), WAVE(kEcg06), WAVE(kEcg07), WAVE(kEcg08), WAVE(kEcg09),
    WAVE(kEcg10), WAVE(kEcg11), WAVE(kEcg12), WAVE(kEcg13), WAVE(kEcg14),
    WAVE(kEcg15), WAVE(kEcg16), WAVE(kEcg17), WAVE(kEcg18), WAVE(kEcg19),
};
#undef WAVE

/* DAT_004b92c8: condition colours, index = wave / 4 (status 0 danger .. 3
 * fine, 4 poison). */
static const uint8_t kEcgColour[5][3] = {
    { 192, 0, 0 }, { 255, 127, 0 }, { 216, 216, 0 }, { 0, 255, 0 }, { 0, 0, 0 },
};

/* Condition-word blink tables (DAT_004b92f8 DANGER, DAT_004b92f0 CAUTION):
 * row index n chosen by how many thresholds the sweep position has passed. */
static const uint8_t kDangerAt[9]  = { 3, 7, 33, 37, 43, 47, 73, 77, 80 };
static const uint8_t kDangerN[10]  = { 0, 2, 1, 2, 0, 2, 1, 2, 0, 0 };
static const uint8_t kCautionAt[7] = { 12, 17, 20, 60, 63, 68, 80 };
static const uint8_t kCautionN[8]  = { 0, 3, 2, 1, 2, 3, 0, 0 };

/* ------------------------------------------------------------------ */
/* Items                                                               */
/* ------------------------------------------------------------------ */

static void draw_empty(int x, int y)
{
    const SrUiTex* blue = SrUiGl_Tex(SRT_BLUE);
    if (blue)
        SrUiGl_Sprite(blue, 0, 0, 40, 30, (float)x, (float)y);
}

/* Upstream NativeItem / Duke re_ov_item: icon, then the STATUS.TIM digits
 * (%03d, leading zeros suppressed, the last digit always drawn) at y+20. */
void SrUiStatus_DrawItem(const SrSlot* s, int x, int y, int preview)
{
    const SrUiTex* status = SrUiGl_Tex(SRT_STATUS);

    if (preview)
        SrUiGl_SetClip(0, 88, 320, 118);

    if (!s || s->reId == 0)
        draw_empty(x, y);
    else
    {
        int sheet = 0;
        int row   = SrItems_SlotIcon(s, &sheet);
        const SrUiTex* icons = SrUiGl_Tex(sheet ? SRT_ICON_MIX : SRT_ICON_ALL);
        int count = SrUiGl_IconCount(sheet ? 1 : 0);
        if (icons && row >= 0 && (count <= 0 || row < count) && (row + 1) * 30 <= icons->h)
            SrUiGl_Sprite(icons, 0, row * 30, 40, 30, (float)x, (float)y);
        else
            draw_empty(x, y);

        if (status && SrItems_SlotShowsQty(s))
        {
            int qty = s->qty, n, drawn = 0;
            int cx = x + (s->reId < 11 ? 4 : 14);
            for (n = 0; n < 3; n++)
            {
                int d = n == 0 ? qty / 100 % 10 : n == 1 ? qty / 10 % 10 : qty % 10;
                if (d != 0 || drawn || n == 2)
                {
                    SrUiGl_Sprite(status, 128, d * 8, 8, 8, (float)cx, (float)(y + 20));
                    drawn = 1;
                }
                /* Ammo (ids > 10) always advances, so its count right-aligns. */
                if (drawn || s->reId > 10)
                    cx += 8;
            }
        }
    }

    if (preview)
        SrUiGl_ClearClip();
}

/* ------------------------------------------------------------------ */
/* ECG + heal sweep (menu_draw_health_bar 0x00437fd0)                 */
/* ------------------------------------------------------------------ */

static void wave_heights(int wave, int ys[48])
{
    int i, x;
    const SrUiWave* w;

    memset(ys, 0, 48 * sizeof(int));
    if (wave < 0) wave = 0;
    if (wave > 19) wave = 19;
    w = &kWaves[wave];
    for (i = 0; i < w->n; i++)
    {
        int a = w->rec[i][0], b = w->rec[i][1];
        for (x = a; x <= b && x < 48; x++)
            if (x >= 0)
                ys[x] = w->rec[i][2] + (x - a) * w->rec[i][3];
    }
}

/* trail 15 = primary sweep in the status colour; trail 31 = the lagging
 * secondary whose channels fade by (c >> 5) per pixel behind its head
 * (FUN_00438800). Segments join consecutive samples like Duke's pre-render. */
static void draw_ecg_trace(int wave, int sweep, int trail)
{
    int ys[48], x, col = wave / 4;
    int x0 = sweep > 84 ? sweep : 84;
    int x1 = sweep + trail < 131 ? sweep + trail : 131;

    if (col < 0) col = 0;
    if (col > 4) col = 4;
    wave_heights(wave, ys);
    for (x = x0; x <= x1; x++)
    {
        int c[3], k, a = x - 84, b = x - 83 < 47 ? x - 83 : 47;
        for (k = 0; k < 3; k++)
        {
            c[k] = kEcgColour[col][k];
            if (trail != 15)
            {
                c[k] -= (sweep + 31 - x) * (c[k] >> 5);
                if (c[k] < 0) c[k] = 0;
            }
        }
        SrUiGl_Line(84 + a, 162 + ys[a], 84 + b, 162 + ys[b], c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, 1.0f);
    }
}

static void draw_condition_word(const SrMenu* m, const SrUiTex* status)
{
    int k = m->ecgWave / 4, v = 0, n = 0, t = m->ecgSweep - 53, i;

    if (!status)
        return;
    if (k == 0)
    {
        for (i = 0; i < 9 && t >= kDangerAt[i]; i++) {}
        n = kDangerN[i];
        if (!n) return;
        v = 48 + 8 * n;
    }
    else if (k == 1)
    {
        for (i = 0; i < 7 && t >= kCautionAt[i]; i++) {}
        n = kCautionN[i];
        if (!n) return;
        v = 24 + 8 * n;
    }
    else if (k >= 4)
        v = 64; /* poison word row; no blink table recovered, shown steady */
    SrUiGl_Sprite(status, 96, v, 32, 8, 100.0f, 168.0f);
}

static void draw_heal_sweep(const SrMenu* m)
{
    int sweep = m->healSweep, behind = 146 - sweep, y, count, green, line;

    if (behind < 0) behind = 0;
    y     = sweep > 146 ? sweep : 146;
    count = 15 - behind;
    green = 255 - behind * 16;
    SrUiGl_Rect(84.0f, 146.0f, 48.0f, 30.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    for (line = 0; line < count; line++)
    {
        float c;
        if (y + line >= 176)
            break;
        c = (float)(green - line * 16 > 0 ? green - line * 16 : 0) / 255.0f;
        /* Heal-item colour: green, white when it also cures, blue otherwise. */
        if (m->healCures == 1)
            SrUiGl_Rect(84.0f, (float)(y + line), 48.0f, 1.0f, c, c, c, 1.0f);
        else if (m->healCures == 2)
            SrUiGl_Rect(84.0f, (float)(y + line), 48.0f, 1.0f, 0.0f, 0.0f, c, 1.0f);
        else
            SrUiGl_Rect(84.0f, (float)(y + line), 48.0f, 1.0f, 0.0f, c, 0.0f, 1.0f);
    }
}

/* ------------------------------------------------------------------ */
/* Item box (draw_itembox_menu 0x004947c0, Duke re_ov_box)             */
/* ------------------------------------------------------------------ */

static void draw_box(const SrMenu* m)
{
    const SrUiTex* box = SrUiGl_Tex(SRT_BOX);
    int i, rows, slide = m->boxSlide, sel = m->boxSelected % SR_BOX_SLOTS;

    if (box)
        for (i = 0; i < 8; i++)
            SrUiGl_Sprite(box, kBoxParts[i].u, kBoxParts[i].v, kBoxParts[i].w, kBoxParts[i].h,
                          (float)kBoxParts[i].x, (float)kBoxParts[i].y);

    /* Three names ending at the cursor slot (four while sliding); the middle
     * row is the selected box slot. */
    rows = slide ? 4 : 3;
    for (i = 0; i < rows; i++)
    {
        int k = (sel + 47 + i) % SR_BOX_SLOTS;
        int y = 35 - slide + i * 15;
        if (g_SrInv.box[k].reId)
            SrUiText_Ascii(SrItems_SlotName(&g_SrInv.box[k]), 42, y, SRUI_COL_WHITE, -1);
        else
            SrUiText_Ascii("_Nothing_", 42, y, SRUI_COL_GRAY, -1);
    }

    SrUiStatus_DrawItem(&g_SrInv.box[sel], 92, 88 - slide * 2, 1);
    if (slide > 0)
        SrUiStatus_DrawItem(&g_SrInv.box[(sel + 1) % SR_BOX_SLOTS], 92, 118 - slide * 2, 1);

    /* Yellow line where the 48-slot ring wraps. */
    if (((sel - 1) & 255) > 44)
    {
        int y = 49 - slide + (sel > 0 ? (48 - sel) * 15 : 0);
        SrUiGl_Rect(42.0f, (float)y, 127.0f, 1.0f, 1.0f, 0xef / 255.0f, 0.0f, 1.0f);
    }

    /* draw_rect fade weight 112: shadows that make the middle row read lighter. */
    SrUiGl_Rect(42.0f, 34.0f, 126.0f, 15.0f, 0.0f, 0.0f, 0.0f, 112.0f / 255.0f);
    SrUiGl_Rect(42.0f, 64.0f, 126.0f, 16.0f, 0.0f, 0.0f, 0.0f, 112.0f / 255.0f);
    if (m->boxState < 2)
    {
        SrUiGl_Rect(42.0f, 34.0f, 126.0f, 46.0f, 0.0f, 0.0f, 0.0f, 112.0f / 255.0f);
        SrUiGl_Rect(92.0f, 88.0f, 40.0f, 30.0f, 0.0f, 0.0f, 0.0f, 112.0f / 255.0f);
    }
    SrUiGl_Rect(210.0f, 16.0f, 94.0f, 16.0f, 0.0f, 0.0f, 0.0f, 112.0f / 255.0f);
    SrUiGl_Rect(210.0f, 32.0f, 47.0f, 16.0f, 0.0f, 0.0f, 0.0f, 112.0f / 255.0f);
    for (i = 0; i < 5; i++)
        SrUiGl_Rect(kBoxMasks[i][0], kBoxMasks[i][1], kBoxMasks[i][2], kBoxMasks[i][3], 0.0f, 0.0f, 0.0f, 1.0f);

    /* 48-px scroll strip: three 1-px markers following the cursor slot. */
    if (box)
        for (i = 0; i < 3; i++)
        {
            int t = (sel + 47 + i + (m->boxDir < 0 ? 1 : 0)) % SR_BOX_SLOTS;
            SrUiGl_Sprite(box, 64, 56, 6, 1, 176.0f, (float)(33 + t));
        }
}

/* ------------------------------------------------------------------ */
/* Status layer (Duke re_ov_status)                                    */
/* ------------------------------------------------------------------ */

static const SrSlot* inv_slot(int i)
{
    static const SrSlot empty = { 0, 0, 0, 0 };
    if (i < 0 || i >= SR_INV_SLOTS || i >= g_SrInv.used)
        return &empty;
    return &g_SrInv.slot[i];
}

static void draw_action_window(const SrMenu* m, const SrUiTex* status)
{
    int c, i;
    const SrSlot* s = inv_slot(m->selected);
    /* EQUIP replaces USE on the first row for weapons (ids 1..10). */
    int weapon = s->reId >= 1 && s->reId <= 10;

    c = m->actionClosing ? m->actionDelay : 8 - m->actionDelay;
    if (c < 1) c = 1;
    if (c > 8) c = 8;
    for (i = 0; i < 3; i++)
    {
        int part = i == 0 ? (weapon ? 0 : 1) : i + 1;
        int v    = part * 24;
        if (m->actionClosing)
            SrUiGl_Sprite(status, (16 - c) * 6, v + (8 - c) * 3, c * 6, c * 3, (float)(192 - c * 6),
                          (float)(81 - c * 3 + i * 24));
        else
            SrUiGl_Sprite(status, 48, v, c * 6, c * 3, 144.0f, (float)(57 + i * 24));
    }
    if (m->actionDelay == 0)
        SrUiGl_Sprite(status, 48, 96, 48, 24, 144.0f, (float)(57 + m->actionOption * 24));
}

void SrUiStatus_Draw(void)
{
    const SrMenu*  m      = &g_SrMenu;
    const SrUiTex* status = SrUiGl_Tex(SRT_STATUS);
    int i, more = 1;

    /* The world is never visible behind the RE status layer. */
    SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, 1.0f);

    if (m->viewerMode)
        SrUiViewer_Draw();

    /* menu_draw_cursor depth 0x19 sits behind the frame (depth 20/21). */
    if (status && m->selected < 0 && m->selected >= -4 && !m->boxOpen && m->promptKind == 0 && m->viewerMode == 0)
        SrUiGl_Sprite(status, 0, 80, 48, 16, kSlotPos[m->selected + 4][0], kSlotPos[m->selected + 4][1]);

    if (status)
    {
        for (i = 0; i < (int)(sizeof(kFrame) / sizeof(kFrame[0])); i++)
            SrUiGl_Blit(status, kFrame[i].u, kFrame[i].v, kFrame[i].w, kFrame[i].h, kFrame[i].x, kFrame[i].y,
                        kFrame[i].w, kFrame[i].h, kFrame[i].flags, 1.0f, 1.0f, 1.0f, 1.0f);
        for (i = 0; i < 4; i++)
            SrUiGl_Sprite(status, kTabUv[i][0], kTabUv[i][1], 48, 16, kSlotPos[i][0], kSlotPos[i][1]);
    }

    for (i = 0; i < SR_INV_SLOTS; i++)
        SrUiStatus_DrawItem(inv_slot(i), kSlotPos[i + 4][0], kSlotPos[i + 4][1], 0);
    SrUiStatus_DrawItem(inv_slot(g_SrInv.equipped), 160, 146, 0);

    {
        const SrUiTex* face = SrUiGl_Tex(SRT_FACE);
        if (face)
            SrUiGl_Sprite(face, 32, 0, 30, 30, 22.0f, 146.0f);
    }

    if (m->healSweep == 0)
    {
        SrUiGl_SetClip(84, 145, 132, 175);
        draw_ecg_trace(m->ecgOldWave, m->ecgSecondary, 31);
        draw_ecg_trace(m->ecgWave, m->ecgSweep, 15);
        SrUiGl_ClearClip();
        draw_condition_word(m, status);
    }
    else
        draw_heal_sweep(m);

    if (m->boxOpen)
        draw_box(m);

    /* CHECK viewer: the item name, or its description once decide was pressed. */
    if (m->viewerMode == 1)
    {
        more = 0;
        if (SrUi_MsgActive())
            SrUiMsg_Draw();
        else if (m->viewerSlot.reId || m->viewerSlot.shId)
            SrUiText_Ascii(SrItems_SlotName(&m->viewerSlot), 48, 186, SRUI_COL_WHITE, -1);
    }
    if (more && (m->promptKind > 0 || SrUi_MsgActive()))
    {
        more = 0;
        /* Inside the pickup viewer the question waits for the intro spin. */
        if (!(m->viewerMode && (m->viewerStep < 64 || m->viewerExit)))
            SrUiMsg_Draw();
    }
    if (!more)
        return;

    if (status && m->selected >= 0 && m->selected < SR_INV_SLOTS && !(m->boxOpen && m->boxState >= 2))
    {
        int u = (m->cursorBlink & 32) == 0 ? 168 : 128;
        SrUiGl_Sprite(status, u, 224, 40, 30, kSlotPos[m->selected + 4][0], kSlotPos[m->selected + 4][1]);
    }
    if (status && m->actionMenu && m->selected >= 0)
        draw_action_window(m, status);
    if (m->selected >= 0 && !m->boxOpen && m->selected < g_SrInv.used)
        SrUiText_Ascii(SrItems_SlotName(inv_slot(m->selected)), 48, 186, SRUI_COL_WHITE, -1);
}

/* ------------------------------------------------------------------ */
/* Typewriter (Duke re_ov_typewriter; RE 8-row screen, M4 logic)       */
/* ------------------------------------------------------------------ */

void SrUiTypewriter_Draw(void)
{
    const SrMenu*  m  = &g_SrMenu;
    const SrUiTex* tw = SrUiGl_Tex(SRT_TYPE);
    int i, rowY;

    if (m->saveState == 7)
    {
        int32_t f = m->saveFade >> 1;
        int     a = (f > 32767 ? 32767 : f) >> 7;
        SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, (a > 255 ? 255 : a) / 255.0f);
        return;
    }

    SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, 1.0f);
    if (tw)
        SrUiGl_Sprite(tw, 0, 0, 320, 240, 0.0f, 0.0f);
    SrUiText_Ascii("SAVE GAME", 124, 13, SRUI_COL_WHITE, -1);
    for (i = 0; i < 8; i++)
    {
        char line[40];
        int  limit = -1;
        if (m->saveRows[i] < 0)
            strcpy(line, "-----\\--\\  -----------------");
        else
        {
            int n = m->saveRows[i] % 100;
            /* Area name: SH has no RE room title; the town stands in for it. */
            strcpy(line, "JILL \\00\\  SILENT HILL");
            line[6] = (char)('0' + n / 10);
            line[7] = (char)('0' + n % 10);
        }
        if (m->saveState == 6 && m->saveSlot == i)
            limit = m->saveReveal;
        SrUiText_Ascii(line, 55, 45 + i * 16, SRUI_COL_WHITE, limit);
    }
    SrUiText_Ascii("DO NOT SAVE", 55, 173, SRUI_COL_WHITE, -1);

    rowY = 45 + m->saveSlot * 16;
    if (m->saveState == 3)
    {
        SrUiText_Ascii("OK TO OVERWRITE THE DATA?", 49, 193, SRUI_COL_GREEN, -1);
        SrUiText_Ascii(" YES  NO ", 118, 209, SRUI_COL_WHITE, -1);
        SrUiText_Glyph(SRUI_GLYPH_ARROW, 47.0f, (float)rowY, SRUI_COL_WHITE);
        if (m->saveBlink == 0)
            SrUiText_Glyph(SRUI_GLYPH_ARROW, (float)(118 + m->saveChoice * 40), 209.0f, SRUI_COL_WHITE);
    }
    else if (m->saveState != 6 && m->saveBlink == 0)
        SrUiText_Glyph(SRUI_GLYPH_ARROW, 47.0f, (float)rowY, SRUI_COL_WHITE);
}
