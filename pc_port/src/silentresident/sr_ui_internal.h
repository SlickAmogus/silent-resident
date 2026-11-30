/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SR_UI_INTERNAL_H
#define SR_UI_INTERNAL_H

/* Private glue between the ui module's files. Deliberately free of GL and SH
 * types: sr_ui_death.c includes game.h (it hosts SH's GameOver/MainMenu
 * hooks), the GL files include glad, and both need this header. Everything
 * drawn goes through the SrUiGl_* batch below, which only sr_ui_gl.c
 * implements with real GL calls. */

#include "sr.h"

/* ---------------------------------------------------------------------------
 * Textures (sr_ui_gl.c). Decoded from the user's RE1 files on the render
 * thread on first use; a missing file is logged once and yields NULL.
 * ------------------------------------------------------------------------- */

typedef struct
{
    unsigned int id; /* GLuint */
    int          w, h;
} SrUiTex;

enum
{
    SRT_STATUS = 0, /* Data/STATUS.TIM, CLUT row 0: frame, tabs, cursors, digits, words */
    SRT_BLUE,       /* Data/BLUE.TIM: empty slot 40x30 */
    SRT_FACE,       /* Data/Statface.tim: portrait */
    SRT_BOX,        /* Data/ITEMBOXn.TIM: item box frame */
    SRT_FONT,       /* Data/fontus.tim: 8x14 glyphs */
    SRT_DIED,       /* Data/DIED.TIM */
    SRT_TITLE,      /* Data/TITLE.PIX 320x240 opaque */
    SRT_PRESS,      /* Data/t_press.tim: PRESS ANY BUTTON / NEW GAME / LOAD GAME */
    SRT_TYPE,       /* Data/TYPE00.TIM: typewriter screen */
    SRT_ICON_ALL,   /* Data/ITEM_ALL.PIX through STATUS.TIM CLUT row 2 */
    SRT_ICON_MIX,   /* Data/ITEM_MIX.PIX through STATUS.TIM CLUT row 2 */
    SRT_COUNT
};

const SrUiTex* SrUiGl_Tex(int which);
int            SrUiGl_IconCount(int sheet); /* 0 ITEM_ALL, 1 ITEM_MIX */
void           SrUiGl_Retire(unsigned int texId); /* deferred glDeleteTextures */
/* Uploads RGBA as a NEAREST/CLAMP texture (render thread only). */
unsigned int   SrUiGl_Upload(const uint8_t* rgba, int w, int h);

/* ---------------------------------------------------------------------------
 * Native 320x240 frame mapped into the current GL viewport (uniform scale,
 * centred, square pixels). Valid between SrUiGl_Begin and SrUiGl_End.
 * ------------------------------------------------------------------------- */

typedef struct
{
    int   vpX, vpY, vpW, vpH; /* GL_VIEWPORT at Begin */
    float s;                  /* viewport pixels per RE pixel */
    float ox, oy;             /* top-left of the 320x240 frame inside the viewport, y down */
} SrUiMap;

extern SrUiMap g_SrUiMap;

#define SRUI_FLIPH 1
#define SRUI_FLIPV 2

int  SrUiGl_Begin(void); /* 0 = cannot draw this frame (no viewport / shader failed) */
void SrUiGl_End(void);   /* flushes and restores every GL state Begin touched */
void SrUiGl_Flush(void);
/* Re-binds the overlay program/VAO/attribs/blend after foreign GL (the viewer). */
void SrUiGl_Rebind(void);

/* Source rect (u,v,w,h) in texels -> destination (x,y,dw,dh) in RE pixels. */
void SrUiGl_Blit(const SrUiTex* t, int u, int v, int w, int h, float x, float y, float dw, float dh,
                 int flags, float r, float g, float b, float a);
/* 1:1 opaque sprite. */
void SrUiGl_Sprite(const SrUiTex* t, int u, int v, int w, int h, float x, float y);
/* 1 and the path when <gamedata>/silentresident/title.png replaces TITLE.PIX. */
int  SrUiGl_TitleOverridePath(char* out, size_t outSize);
void SrUiGl_Rect(float x, float y, float w, float h, float r, float g, float b, float a);
/* Inclusive 1-px line (PIL ImageDraw.line semantics, which Duke's ECG frames used). */
void SrUiGl_Line(int x0, int y0, int x1, int y1, float r, float g, float b, float a);
/* Whole viewport, not just the 320x240 frame (widescreen sides stay covered). */
void SrUiGl_FillScreen(float r, float g, float b, float a);
/* Clip rect in RE pixels (x1/y1 exclusive); applies to Blit/Rect/Line. */
void SrUiGl_SetClip(int x0, int y0, int x1, int y1);
void SrUiGl_ClearClip(void);

/* ---------------------------------------------------------------------------
 * Text + message engine (sr_ui_text.c)
 * ------------------------------------------------------------------------- */

enum
{
    SRUI_COL_WHITE = 0,
    SRUI_COL_GREEN = 1,
    SRUI_COL_RED   = 2,
    SRUI_COL_GRAY  = 3
};

/* Glyph codes of fontus.tim that code draws directly (not via a stream). */
#define SRUI_GLYPH_ARROW     2  /* right arrow: Yes/No and typewriter cursor */
#define SRUI_GLYPH_PAGEWAIT 11  /* down arrow: page-wait cursor */

#define SRUI_MSG_MAX 512

typedef struct
{
    uint8_t s[SRUI_MSG_MAX]; /* RE message stream (glyph + control codes) */
    int     len;
    int     offset;    /* revealed up to here */
    int     pageStart;
    int     state;     /* 0 idle, 1 typing, 2 page wait, 4 choice, 5 end wait */
    int     timer;
    int     blink;     /* 0..255, decremented while not typing */
    int     choice;    /* 0 first option (Yes), 1 second (No) */
    int     custom;    /* 1 = MsgChoice options instead of "Yes  No" */
    uint8_t opt[2][32];
    int     optLen[2];
} SrUiMsg;

extern SrUiMsg g_SrUiMsg;

int  SrUiText_Code(int ascii);
/* ASCII -> stream codes ('\n' newline, '\f' page break, "\\i" green item name).
 * Returns the encoded length (never more than cap). */
int  SrUiText_Encode(const char* ascii, const char* itemName, uint8_t* out, int cap);
void SrUiText_Glyph(int code, float x, float y, int colour);
/* Plain ASCII line at (x,y); maxGlyphs < 0 = all. Returns the end x. */
int  SrUiText_Ascii(const char* ascii, int x, int y, int colour, int maxGlyphs);
/* Draws the running message (text, page-wait cursor, choice + arrow). */
void SrUiMsg_Draw(void);

/* ---------------------------------------------------------------------------
 * Status screen, item box, typewriter (sr_ui_status.c)
 * ------------------------------------------------------------------------- */

void SrUiStatus_Draw(void);     /* whole status layer incl. box, viewer, prompts */
void SrUiStatus_DrawItem(const SrSlot* s, int x, int y, int preview);
void SrUiTypewriter_Draw(void);

/* ---------------------------------------------------------------------------
 * Item viewer (sr_ui_viewer.c, GL). Draws g_SrMenu.viewerSlot into the
 * 160x120 window at (32,16): offscreen IVM, else the icon scaled 3x.
 * ------------------------------------------------------------------------- */

void SrUiViewer_Draw(void);

/* ---------------------------------------------------------------------------
 * Death display (stage 3), RE title (stage 4) and the boot splash
 * (sr_ui_death.c). Logic runs on the game thread; Draw reads this state.
 * ------------------------------------------------------------------------- */

typedef struct
{
    int     active;      /* SrUi_DeathBegin ran; cleared after the title hands off */
    int     hosted;      /* vanilla GameOver step-0 bookkeeping done */
    int     machine;     /* DeathDisplayStep machine 1..5 */
    int     image;
    int     rect;
    int     hold;
    int     stepTick;
    int32_t fade;        /* -1 = no wash */
    int     fadeType;    /* 1 white, 2 black */
    int     soundFade;
    int     titleOption; /* stage 4: 0 PRESS ANY BUTTON, 1 NEW GAME, 2 LOAD GAME */
    int     request;     /* chosen option waiting for the GameOver host to warm boot */
} SrUiDeath;

extern SrUiDeath g_SrUiDeath;

typedef struct
{
    int     active;
    int     option; /* 0 PRESS ANY BUTTON, 1 NEW GAME, 2 LOAD GAME */
    int     resume; /* option to reopen on: a cancelled LOAD comes back to LOAD */
    int32_t fade;
} SrUiSplash;

extern SrUiSplash g_SrUiSplash;

void SrUiDeath_Step(void); /* one RE tick of stage 3/4 */
void SrUiDeath_Draw(void);
void SrUiTitle_Draw(int option, int32_t fade);

#endif /* SR_UI_INTERNAL_H */
