/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * sr_ui.c - Silent Resident UI entry points.
 *
 * SrUi_Draw is hook H19, called from DbgOverlay_Render after the frame was
 * captured (so RE UI is never baked into SH's pause freeze-frame). It mirrors
 * Duke's re_render_overlay: the death/title screens and the typewriter own
 * the whole picture; otherwise the status layer (which also hosts prompts and
 * the item viewer), a bare message over the world, the stage-2 white death
 * fade and the menu black fade, bottom to top.
 *
 * Game-thread code only changes state; all drawing happens here.
 */

#include "sr.h"
#include "sr_ui_internal.h"

void SrUi_Tick(void)
{
    if (!Sr_Active())
        return;
    /* Stage 3/4 while SR still hosts the frame from gameplay (before or
     * instead of the GameOver host, which steps the same machine itself). */
    if (g_SrPlayer.deathStage >= 3)
    {
        if (!g_SrUiDeath.active)
            SrUi_DeathBegin();
        SrUiDeath_Step();
    }
}

void SrUi_Draw(void)
{
    const SrMenu* m = &g_SrMenu;
    int death, splash, typewriter, status, msg, white, fade;

    if (!Sr_Active())
        return;

    death      = g_SrPlayer.deathStage >= 3 && g_SrUiDeath.active;
    splash     = g_SrUiSplash.active;
    typewriter = m->saveState > 0;
    status     = m->statusOpen || m->boxOpen || m->promptKind > 0 || m->viewerMode > 0;
    msg        = SrUi_MsgActive();
    white      = g_SrPlayer.deathStage == 2 && g_SrPlayer.deathFade > 0;
    fade       = m->fadeMode > 0 && m->fade > 0;
    if (!death && !splash && !typewriter && !status && !msg && !white && !fade)
        return;

    if (!SrUiGl_Begin())
        return;

    if (death)
        SrUiDeath_Draw();
    else if (splash)
        SrUiTitle_Draw(g_SrUiSplash.option, g_SrUiSplash.fade);
    else if (typewriter)
        SrUiTypewriter_Draw();
    else
    {
        if (status)
            SrUiStatus_Draw();
        else if (msg)
            SrUiMsg_Draw();
        if (white)
        {
            int32_t f = g_SrPlayer.deathFade > 0x8000 ? 0x8000 : g_SrPlayer.deathFade;
            SrUiGl_FillScreen(1.0f, 1.0f, 1.0f, (float)f / 32768.0f);
        }
        if (fade)
        {
            /* Duke re_ov_wash: alpha = fade >> 7 of 255. */
            int32_t f = m->fade > 32767 ? 32767 : m->fade;
            SrUiGl_FillScreen(0.0f, 0.0f, 0.0f, (float)(f >> 7) / 255.0f);
        }
    }

    SrUiGl_End();
}
