/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sr_ui_text.c - RE1 font and message engine.
 *
 * Encoder: PrintText.h STR / pft_encode_char, as Resident-Duke
 * tools/re1_ui_assets.py maps it. Engine: the simplified
 * UpdateMessageDisplay (Rendering.cpp 0x004557b0) state machine upstream and
 * Duke (messages.con) run for every prompt RE1 shows in this slice; draw
 * mirrors message_render_chars (0x00456020).
 *
 * Logic runs per RE tick on the game thread (SrUi_MsgStep); SrUiMsg_Draw only
 * reads g_SrUiMsg on the render thread. No GL here: glyphs go through the
 * SrUiGl batch. The engine plays no sounds: the items module's ConfirmPrompt
 * plays "decide" for every answer, as upstream does.
 */

#include <string.h>

#include "sr.h"
#include "sr_ui_internal.h"
#include "sh_log.h"

SrUiMsg g_SrUiMsg;

/* Stream control codes (PrintText.h). */
#define MSG_END      0x01 /* next byte: 0 = wait for input */
#define MSG_NEWLINE  0x02
#define MSG_PAGE     0x03 /* next byte: delay operand */
#define MSG_COLOUR   0x05 /* next byte: 0 white 1 green 2 red 3 gray */
#define MSG_CHOICE   0x08

/* ------------------------------------------------------------------ */
/* Encoder                                                             */
/* ------------------------------------------------------------------ */

int SrUiText_Code(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A' + 0x1D;
    if (c >= 'a' && c <= 'z') return c - 'a' + 0x3D;
    if (c >= '0' && c <= '9') return c - '0' + 0x0C;
    switch (c)
    {
        case ' ':  return 0x00;
        case '_':  return 0x00;
        case '!':  return 0x1A;
        /* Duke maps every quote to the closing glyph; the opening one (0x78)
         * only appears in hand-authored decomp streams. */
        case '"':  return 0x19;
        case ',':  return 0x18;
        case '.':  return 0x79;
        case ':':  return 0x16;
        case ';':  return 0x17;
        case '?':  return 0x1B;
        case '\'': return 0x3A;
        case '(':  return 0x37;
        case ')':  return 0x39;
        case '-':  return 0x3B;
        case '/':  return 0x38;
        case '\\': return 0x38; /* typewriter rows "JILL \03\" use the slash */
        default:   return 0x1B; /* pft_encode_char's fallback is '?' */
    }
}

static int put(uint8_t* out, int n, int cap, int b)
{
    if (n < cap)
        out[n++] = (uint8_t)b;
    return n;
}

int SrUiText_Encode(const char* ascii, const char* itemName, uint8_t* out, int cap)
{
    int n = 0;

    if (!ascii || !out || cap <= 0)
        return 0;
    while (*ascii)
    {
        unsigned char c = (unsigned char)*ascii++;
        if (c == '\n')
            n = put(out, n, cap, MSG_NEWLINE);
        else if (c == '\f')
        {
            n = put(out, n, cap, MSG_PAGE);
            n = put(out, n, cap, 0);
        }
        else if (c == '\\' && *ascii == 'i')
        {
            /* "\i" = 05 01 06 00 05 00: the name tag expands in place (the
             * engine pre-expands code 6, so it costs no extra delay). */
            const char* nm = itemName ? itemName : "";
            ascii++;
            n = put(out, n, cap, MSG_COLOUR);
            n = put(out, n, cap, SRUI_COL_GREEN);
            while (*nm)
                n = put(out, n, cap, SrUiText_Code((unsigned char)*nm++));
            n = put(out, n, cap, MSG_COLOUR);
            n = put(out, n, cap, SRUI_COL_WHITE);
        }
        else
            n = put(out, n, cap, SrUiText_Code(c));
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* Glyph drawing                                                       */
/* ------------------------------------------------------------------ */

/* CLUT tint of AddTintSprite 0x0046e0a0 as Duke multiplies it. */
static void colour_rgb(int colour, float* r, float* g, float* b)
{
    switch (colour)
    {
        case SRUI_COL_GREEN: *r = 0.0f;  *g = 1.0f;  *b = 0.0f;  break;
        case SRUI_COL_RED:   *r = 1.0f;  *g = 0.0f;  *b = 0.0f;  break;
        case SRUI_COL_GRAY:  *r = 0.8f;  *g = 0.8f;  *b = 0.8f;  break;
        default:             *r = 1.0f;  *g = 1.0f;  *b = 1.0f;  break;
    }
}

void SrUiText_Glyph(int code, float x, float y, int colour)
{
    const SrUiTex* font = SrUiGl_Tex(SRT_FONT);
    float r, g, b;

    if (!font || code <= 0 || code > 255)
        return;
    colour_rgb(colour, &r, &g, &b);
    /* fontus.tim: 18 glyphs per row of 8x14 cells; the game text starts at v=28. */
    SrUiGl_Blit(font, (code % 18) * 8, 28 + (code / 18) * 14, 8, 14, x, y, 8.0f, 14.0f, 0, r, g, b, 1.0f);
}

int SrUiText_Ascii(const char* ascii, int x, int y, int colour, int maxGlyphs)
{
    int n = 0;

    if (!ascii)
        return x;
    while (*ascii && (maxGlyphs < 0 || n < maxGlyphs))
    {
        int code = SrUiText_Code((unsigned char)*ascii++);
        if (code)
            SrUiText_Glyph(code, (float)x, (float)y, colour);
        x += 8;
        n++;
    }
    return x;
}

/* ------------------------------------------------------------------ */
/* Message engine                                                      */
/* ------------------------------------------------------------------ */

/* Decomp per-char delay is 1 << (g_bGameActive == 0); upstream/Duke use 1
 * inside the pickup viewer and 2 everywhere else. */
static int msg_delay(void)
{
    return g_SrMenu.viewerMode == 2 ? 1 : 2;
}

static void msg_start(const char* ascii, const char* itemName)
{
    SrUiMsg* m = &g_SrUiMsg;

    memset(m, 0, sizeof(*m));
    m->len   = SrUiText_Encode(ascii, itemName, m->s, SRUI_MSG_MAX - 2);
    m->timer = msg_delay();
    m->state = 1;
}

void SrUi_MsgText(const char* ascii, const char* itemName, int yesNo)
{
    if (!Sr_Active())
        return;
    msg_start(ascii, itemName);
    if (yesNo)
        g_SrUiMsg.s[g_SrUiMsg.len++] = MSG_CHOICE;
    else
    {
        g_SrUiMsg.s[g_SrUiMsg.len++] = MSG_END;
        g_SrUiMsg.s[g_SrUiMsg.len++] = 0;
    }
    if (g_SrCfgDebug)
        SH_DBG("[SR] msg \"%s\" yesNo=%d", ascii ? ascii : "", yesNo);
}

void SrUi_MsgChoice(const char* ascii, const char* opt0, const char* opt1)
{
    int k;

    if (!Sr_Active())
        return;
    msg_start(ascii, NULL);
    g_SrUiMsg.s[g_SrUiMsg.len++] = MSG_CHOICE;
    g_SrUiMsg.custom = 1;
    for (k = 0; k < 2; k++)
    {
        const char* o = k == 0 ? opt0 : opt1;
        g_SrUiMsg.optLen[k] = SrUiText_Encode(o ? o : "", NULL, g_SrUiMsg.opt[k], (int)sizeof(g_SrUiMsg.opt[k]));
    }
    if (g_SrCfgDebug)
        SH_DBG("[SR] msg choice \"%s\" [%s|%s]", ascii ? ascii : "", opt0 ? opt0 : "", opt1 ? opt1 : "");
}

int SrUi_MsgActive(void)
{
    return Sr_Active() && g_SrUiMsg.state != 0;
}

void SrUi_MsgClose(void)
{
    g_SrUiMsg.state = 0;
}

/* SourceMessageStep (upstream) / re_source_message_step (Duke) plus the
 * prompt input of BeginPrompt's callers: one call per RE tick. */
int SrUi_MsgStep(void)
{
    SrUiMsg* m = &g_SrUiMsg;

    if (!Sr_Active() || m->state == 0)
        return SR_MSG_IDLE;

    switch (m->state)
    {
        case 2: /* page wait */
            if (g_SrPad.pressed & (SR_PAD_DECIDE | SR_PAD_CANCEL))
            {
                m->pageStart = m->offset;
                m->state     = 1;
                m->timer     = msg_delay();
            }
            else
                m->blink = (m->blink - 1) & 255;
            return SR_MSG_BUSY;

        case 4: /* Yes/No: only a FRESH decide confirms; cancel answers No */
            m->blink = (m->blink - 1) & 255;
            if (g_SrPad.pressed & SR_PAD_CANCEL)
            {
                m->choice = 1;
                m->state  = 0;
                return SR_MSG_NO;
            }
            if (g_SrPad.rawEdge & (SR_RAW_LEFT | SR_RAW_RIGHT))
            {
                m->choice ^= 1;
                m->blink = 255;
            }
            if (g_SrPad.pressed & SR_PAD_DECIDE)
            {
                m->state = 0;
                return m->choice == 0 ? SR_MSG_YES : SR_MSG_NO;
            }
            return SR_MSG_BUSY;

        case 5: /* end: any of decide/cancel dismisses */
            m->blink = (m->blink - 1) & 255;
            if (g_SrPad.pressed & (SR_PAD_DECIDE | SR_PAD_CANCEL))
            {
                m->state = 0;
                return SR_MSG_DONE;
            }
            return SR_MSG_BUSY;

        case 1: /* typing: one glyph per delay ticks; control codes are free */
            m->timer = (m->timer - 1) & 255;
            if (m->timer)
                return SR_MSG_BUSY;
            while (m->offset < m->len)
            {
                int c = m->s[m->offset];
                if (c == MSG_CHOICE) { m->state = 4; m->choice = 0; return SR_MSG_BUSY; }
                if (c == MSG_END)    { m->state = 5; return SR_MSG_BUSY; }
                if (c == MSG_PAGE)   { m->offset += 2; m->state = 2; return SR_MSG_BUSY; }
                if (c == MSG_NEWLINE) { m->offset++; continue; }
                if (c == MSG_COLOUR) { m->offset += 2; continue; }
                m->offset++;
                m->timer = msg_delay();
                return SR_MSG_BUSY;
            }
            /* Ran off the end without a terminator: behave like code 1. */
            m->state = 5;
            return SR_MSG_BUSY;

        default:
            m->state = 0;
            return SR_MSG_IDLE;
    }
}

/* message_render_chars: glyphs from pageStart to offset, origin (48,186). */
void SrUiMsg_Draw(void)
{
    const SrUiMsg* m = &g_SrUiMsg;
    int i, x = 48, y = 186, colour = SRUI_COL_WHITE;
    int end;

    if (m->state == 0)
        return;
    end = m->offset < m->len ? m->offset : m->len;
    for (i = m->pageStart; i < end; i++)
    {
        int c = m->s[i];
        if (c == MSG_NEWLINE)        { x = 48; y += 16; }
        else if (c == MSG_COLOUR)    { if (i + 1 < m->len) colour = m->s[i + 1] & 3; i++; }
        else if (c == MSG_PAGE)      { i++; }
        else if (c == MSG_END || c == MSG_CHOICE) break;
        else if (c == 0)             { x += 8; }
        else                         { SrUiText_Glyph(c, (float)x, (float)y, colour); x += 8; }
    }

    if (m->state == 2 && (m->blink & 24))
        SrUiText_Glyph(SRUI_GLYPH_PAGEWAIT, 153.0f, 216.0f, SRUI_COL_WHITE);

    if (m->state == 4)
    {
        if (!m->custom)
        {
            SrUiText_Ascii("Yes  No", 216, 202, SRUI_COL_WHITE, -1);
            if (m->blink & 48)
                SrUiText_Glyph(SRUI_GLYPH_ARROW, m->choice ? 248.0f : 208.0f, 202.0f, SRUI_COL_WHITE);
        }
        else
        {
            /* SR-only two-option chooser: same row and arrow rule as "Yes  No",
             * right-aligned so long labels stay on the 320 frame. */
            int total = (m->optLen[0] + 2 + m->optLen[1]) * 8;
            int x0 = 304 - total, x1, k;
            if (x0 < 56)
                x0 = 56;
            x1 = x0 + (m->optLen[0] + 2) * 8;
            for (k = 0; k < 2; k++)
            {
                int ox = k == 0 ? x0 : x1, j;
                for (j = 0; j < m->optLen[k]; j++)
                    if (m->opt[k][j])
                        SrUiText_Glyph(m->opt[k][j], (float)(ox + j * 8), 202.0f, SRUI_COL_WHITE);
            }
            if (m->blink & 48)
                SrUiText_Glyph(SRUI_GLYPH_ARROW, (float)((m->choice ? x1 : x0) - 8), 202.0f, SRUI_COL_WHITE);
        }
    }
}
