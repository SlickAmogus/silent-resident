/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sr_ui_death.c - RE1 death display (stage 3), the RE title (stage 4) and the
 * boot title splash, plus the two SH hosts that run them:
 *   H20 Sr_GameOverUpdate  (top of SysState_GameOver_Update, 0x8003A52C)
 *   H21 Sr_TitleUpdate     (top of GameState_MainMenu_Update, 0x8003AB28)
 *
 * Logic is DeathScreen.cpp display_die_screen (0x00443090) / image_update
 * (0x00443550) as upstream DeathDisplayStep and Duke death.con port it; the
 * title is upstream DeathStep stage 4. It runs on the game thread from RE
 * ticks; the draw functions below only read g_SrUiDeath / g_SrUiSplash and
 * go through the GL-free SrUiGl batch, so this file can include game.h.
 *
 * The corpse spin of the RE death scene is M4: stage 3 shows black behind
 * the DIED.TIM art instead of the frozen last frame.
 */

#include <math.h>
#include <string.h>

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/map/map.h"
#include "bodyprog/events/radio.h"

#include "sr.h"
#include "sr_ui_internal.h"
#include "sh_log.h"

SrUiDeath  g_SrUiDeath;
SrUiSplash g_SrUiSplash;
int        g_SrTitleRequest;

/* ------------------------------------------------------------------ */
/* Logic                                                               */
/* ------------------------------------------------------------------ */

void SrUi_DeathBegin(void)
{
    SrUiDeath* d = &g_SrUiDeath;

    if (!Sr_Active())
        return;
    memset(d, 0, sizeof(*d));
    d->active    = 1;
    d->machine   = 1;
    d->image     = 0x3b;
    d->rect      = 0;
    d->fade      = 0x7fff;
    d->fadeType  = 1;
    d->soundFade = 43;
    g_SrPlayer.deathStage = 3;
    /* RE fades the music out over the 43 display steps (~0.7 s). */
    SrAudio_StopBgm(43 * 1000 / 60);
    SrUi_MsgClose();
    SH_DBG("[SR] death display begins");
}

/* Upstream DeathTitle(). */
static void death_title(void)
{
    g_SrPlayer.deathStage      = 4;
    g_SrUiDeath.fade           = 0x7fff;
    g_SrUiDeath.titleOption    = 0;
    SrAudio_StopBgm(0);
}

/* DeathDisplayStep: the decomp runs it at the 60 Hz display rate, so two per
 * RE tick, and the machine itself advances on every other step. */
static void death_display_step(void)
{
    SrUiDeath* d = &g_SrUiDeath;

    if (d->soundFade > 0)
        d->soundFade--;
    if (d->fade >= 0)
    {
        d->fade += d->fadeType == 1 ? -0x180 : 0x180;
        if (d->fade >= 0x8000 || d->fade < 0)
            d->fade = -1;
    }
    d->stepTick ^= 1;
    if (d->stepTick)
    {
        switch (d->machine)
        {
            case 1:
                if (d->fade < 0)
                    d->machine = 2;
                break;
            case 2:
                if (d->rect < 255)
                    d->rect += 3;
                if (d->rect > 0x3f)
                    d->image--;
                if (d->image < 4)
                {
                    d->machine = 3;
                    d->hold    = 0;
                }
                break;
            case 3:
                if (++d->hold > 0x30)
                    d->machine = 4;
                break;
            case 4:
                d->fadeType = 2;
                d->fade     = 0;
                d->image    = 4;
                d->machine  = 5;
                break;
            case 5:
                d->image++;
                if (d->fade < 0)
                    death_title();
                break;
        }
    }
    /* Held decide skips the display (upstream reads pad, not pressed). */
    if (g_SrPlayer.deathStage == 3 && (g_SrPad.pad & SR_PAD_DECIDE))
        death_title();
}

void SrUiDeath_Step(void)
{
    SrUiDeath* d = &g_SrUiDeath;

    if (!Sr_Active() || !d->active || d->request)
        return;

    if (g_SrPlayer.deathStage == 3)
    {
        death_display_step();
        if (g_SrPlayer.deathStage == 3)
            death_display_step();
        return;
    }
    if (g_SrPlayer.deathStage != 4)
        return;

    /* Stage 4: the RE title, fading in at 0x400 per tick. */
    if (d->fade > 0)
    {
        d->fade -= 0x400;
        if (d->fade < 0)
            d->fade = 0;
        return;
    }
    if (d->titleOption == 0)
    {
        if (g_SrPad.pressed & (SR_PAD_DECIDE | SR_PAD_CANCEL | SR_PAD_CHECK))
        {
            d->titleOption = 1;
            SrAudio_Play(SR_SFX_TYPE_B);
        }
        return;
    }
    if (g_SrPad.rawEdge & (SR_RAW_UP | SR_RAW_DOWN))
        d->titleOption = d->titleOption == 1 ? 2 : 1;
    if (g_SrPad.pressed & SR_PAD_DECIDE)
    {
        SrAudio_Play(SR_SFX_TITLE);
        d->request = d->titleOption;
    }
}

/* Vanilla SysState_GameOver_Update step 0 bookkeeping that must survive the
 * RE presentation replacing steps 0..8 (game_sys_states.c ~1515-1530). The
 * death-tip pick is skipped: no tip is shown, so none may be marked seen. */
static void gameover_enter(void)
{
    g_MapOverlayHdr.playerControlFreeze();
    g_SysWork.field_28 = Q12(0.0f);
    if (g_GameWork.autosave.continueCount < 99)
        g_GameWork.autosave.continueCount++;
    MainMenu_SelectedOptionIdxReset();
    /* Vanilla step 5 stops it; the RE display replaces that step. */
    Game_RadioSoundStop();
    g_SrUiDeath.hosted = 1;
    SH_DBG("[SR] GameOver hosted by the RE death display (continues %d)", g_GameWork.autosave.continueCount);
}

/* Vanilla's default case: unfreeze, back to gameplay, warm boot to the menu. */
static void gameover_leave(int request)
{
    g_SrTitleRequest   = request;
    g_SrUiDeath.active = 0;
    g_SrUiDeath.hosted = 0;
    g_SrUiDeath.request = 0;
    g_SrPlayer.deathStage = 0;
    Game_RadioSoundStop();
    SrPad_Prime();
    SrCore_ReleaseWorld();
    SH_DBG("[SR] RE title chose %s -> warm boot", request == 2 ? "LOAD GAME" : "NEW GAME");
    g_MapOverlayHdr.playerControlUnfreeze(0);
    SysWork_StateSetNext(SysState_Gameplay);
    Game_WarmBoot();
}

int Sr_GameOverUpdate(void)
{
    int n;

    if (!Sr_Active())
        return 0;
    /* SH-owned deaths (MAP0_S00 nightmare) keep the vanilla game over:
     * control leaves deathStage at 0 for those. */
    if (g_SrPlayer.deathStage < 3)
        return 0;
    if (!g_SrUiDeath.active)
        SrUi_DeathBegin();

    if (!g_SrUiDeath.hosted)
        gameover_enter();
    SrCore_FreezeWorld();

    n            = g_SrTicksDue;
    g_SrTicksDue = 0;
    while (n-- > 0 && !g_SrUiDeath.request)
    {
        SrPad_Tick();
        SrUiDeath_Step();
    }

    if (g_SrUiDeath.request)
        gameover_leave(g_SrUiDeath.request);
    return 1;
}

int Sr_TitleUpdate(void)
{
    SrUiSplash* s = &g_SrUiSplash;
    int n;

    if (!Sr_Active() || !g_SrCfgTitle)
        return 0;
    /* A chosen option (here or on the death screen) is being run by title.c. */
    if (g_SrTitleRequest)
        return 0;

    if (!s->active)
    {
        char custom[512];

        if (!SrData_Exists("Data/TITLE.PIX") && !SrUiGl_TitleOverridePath(custom, sizeof(custom)))
        {
            static int warned;
            if (!warned)
                SH_DBG("[SR] Data/TITLE.PIX missing - SH main menu instead of the RE title");
            warned = 1;
            return 0;
        }
        s->active = 1;
        s->fade   = 0x7fff;
        s->option = s->resume;
        s->resume = 0;
        /* A confirm still held from the boot screens must not skip it. */
        SrPad_Prime();
        SH_DBG("[SR] RE title");
    }

    n            = g_SrTicksDue;
    g_SrTicksDue = 0;
    while (n-- > 0)
    {
        SrPad_Tick();
        if (s->fade > 0)
        {
            s->fade -= 0x400;
            if (s->fade < 0)
                s->fade = 0;
            continue;
        }
        if (s->option == 0)
        {
            if (g_SrPad.pressed & (SR_PAD_DECIDE | SR_PAD_CANCEL | SR_PAD_CHECK))
            {
                s->option = 1;
                SrAudio_Play(SR_SFX_TYPE_B);
            }
            continue;
        }
        if (g_SrPad.rawEdge & (SR_RAW_UP | SR_RAW_DOWN))
        {
            s->option = s->option == 1 ? 2 : 1;
            SrAudio_Play(SR_SFX_CURSOR);
        }
        if (g_SrPad.pressed & SR_PAD_DECIDE)
        {
            SrAudio_Play(SR_SFX_TITLE);
            g_SrTitleRequest = s->option;
            s->resume        = s->option;
            s->active        = 0;
            SrPad_Prime();
            SH_DBG("[SR] RE title chose %s", s->option == 2 ? "LOAD GAME" : "NEW GAME");
            /* This frame is still ours, so SH's menu never sees the press. */
            return 1;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Draw (render thread, via the GL-free batch)                         */
/* ------------------------------------------------------------------ */

static void wash(int32_t fade, int white)
{
    int a;
    if (fade < 0)
        return;
    if (fade > 32767)
        fade = 32767;
    a = fade >> 7;
    if (a > 255)
        a = 255;
    if (white)
        SrUiGl_FillScreen(1.0f, 1.0f, 1.0f, a / 255.0f);
    else
        SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, a / 255.0f);
}

void SrUiTitle_Draw(int option, int32_t fade)
{
    const SrUiTex* title = SrUiGl_Tex(SRT_TITLE);
    const SrUiTex* press = SrUiGl_Tex(SRT_PRESS);

    SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, 1.0f);
    if (title)
        SrUiGl_Blit(title, 0, 0, title->w, title->h, 0.0f, 0.0f, 320.0f, 240.0f, 0, 1.0f, 1.0f, 1.0f, 1.0f);
    if (press)
    {
        /* TitleScreen.cpp g_titleTextPosTableUsa crops. */
        if (option == 0)
            SrUiGl_Sprite(press, 0, 0, 256, 54, 30.0f, 182.0f);
        else if (option == 1)
            SrUiGl_Sprite(press, 0, 83, 256, 70, 30.0f, 166.0f);
        else
            SrUiGl_Sprite(press, 0, 175, 256, 70, 30.0f, 166.0f);
    }
    wash(fade, 0);
}

/* image_update (0x00443550): DIED.TIM row 0 as 256 one-pixel columns whose
 * height and sine displacement shrink with image^2 (Duke re_ov_death). */
static void draw_wave_strip(int param, const SrUiTex* died)
{
    int32_t phase = param * param * 64;
    int32_t scale = ((phase >> 4) + 0x1600) & 0xffff;
    int32_t base  = -((scale * 64) >> 13);
    float   h     = 64.0f * (float)scale / 4096.0f;
    int     col   = 0;

    while (phase < 65536)
    {
        int32_t ang  = (phase >> 1) & 2047;
        int32_t sine = (int32_t)(sin((double)ang * (2.0 * 3.14159265358979323846 / 2048.0)) * 16384.0) >> 2;
        int32_t wave = (int16_t)(((int64_t)sine * param * param) >> 13);
        int32_t y    = (int16_t)(base - wave);
        SrUiGl_Blit(died, col & 255, 0, 1, 64, (float)(32 + col), (float)(120 + y), 1.0f, h, 0, 1.0f, 1.0f, 1.0f, 1.0f);
        phase += 256;
        col++;
    }
}

void SrUiDeath_Draw(void)
{
    const SrUiDeath* d = &g_SrUiDeath;

    if (g_SrPlayer.deathStage == 4)
    {
        SrUiTitle_Draw(d->titleOption, d->fade);
        return;
    }
    if (g_SrPlayer.deathStage == 3)
    {
        const SrUiTex* died = SrUiGl_Tex(SRT_DIED);
        int i, rect = d->rect > 255 ? 255 : d->rect;

        SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, 1.0f);
        if (died)
        {
            /* s_dieScreenPieces: the 160x120 crop at (0,64) mirrored into quadrants. */
            for (i = 0; i < 4; i++)
                SrUiGl_Blit(died, 0, 64, 160, 120, (float)(160 * (i >> 1)), (float)(120 * (i & 1)), 160.0f, 120.0f,
                            ((i & 1) ? SRUI_FLIPV : 0) | ((i & 2) ? SRUI_FLIPH : 0), 1.0f, 1.0f, 1.0f, 1.0f);
        }
        SrUiGl_Rect(0.0f, 0.0f, 320.0f, 240.0f, 0.0f, 0.0f, 0.0f, rect / 255.0f);
        if (died && d->machine >= 2)
            draw_wave_strip(d->image, died);
        wash(d->fade, d->fadeType == 1);
    }
}
