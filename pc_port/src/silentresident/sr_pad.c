/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident pad: SH controller state -> RE1 PC raw pad word -> remapped
 * pad (PlayerPad_Update 0x0044e000, g_padRemapSubTable0 0x004bf2a0).
 *
 * Reads g_Controller0 only (never SDL), after MainLoop's PC post-processing,
 * so key binds, the console swallow and the debug-camera swallow all apply. */
#include "game.h"
#include "bodyprog/sys/joy.h"
#include "bodyprog/savegame.h"

#include "silentresident/sr.h"
#include "silentresident/sr_control_internal.h"

SrPad g_SrPad;

/* Run state is kept apart from the raw word: with extraWalkRunCtrl the gameplay
 * run modifier inverts, but the shared raw 0x40 bit must still be a true
 * cancel for the menus. */
static uint8_t s_runHeld;

/* config 0 remap: pad bit i is set iff raw & kPadRemap0[i] */
static const uint16_t kPadRemap0[16] = {
    0x1000, 0x2000, 0x4000, 0x8000, 0x1000, 0x4000, 0x0080, 0x0080,
    0x0008, 0x0040, 0x0008, 0x0004, 0x0002, 0x0001, 0x0080, 0x0040
};

static uint16_t SrPad_RawFromFlags(uint32_t f, const s_ControllerConfig* cfg)
{
    uint16_t raw = 0;

    if (f & (ControllerFlag_LStickUp | ControllerFlag_DpadUp))
        raw |= SR_RAW_UP;
    if (f & (ControllerFlag_LStickRight | ControllerFlag_DpadRight))
        raw |= SR_RAW_RIGHT;
    if (f & (ControllerFlag_LStickDown | ControllerFlag_DpadDown))
        raw |= SR_RAW_DOWN;
    if (f & (ControllerFlag_LStickLeft | ControllerFlag_DpadLeft))
        raw |= SR_RAW_LEFT;
    if (f & (cfg->action | cfg->enter))
        raw |= SR_RAW_ACTION;
    /* RE1 shares run and cancel on one button */
    if (f & (cfg->run | cfg->cancel))
        raw |= SR_RAW_CANCEL;
    if (f & cfg->aim)
        raw |= SR_RAW_AIM;
    if (f & cfg->item)
        raw |= SR_RAW_STATUS;
    return raw;
}

void SrPad_Latch(void)
{
    const s_ControllerConfig* cfg = &g_GameWorkPtr->config.controllerConfig;
    uint32_t held    = (uint32_t)g_Controller0->heldBtnFlags;
    uint32_t clicked = (uint32_t)g_Controller0->clickedBtnFlags;

    g_SrPad.latchHeld = SrPad_RawFromFlags(held, cfg);
    g_SrPad.latchTap |= SrPad_RawFromFlags(clicked, cfg);
    s_runHeld = (held & cfg->run) != 0;
}

int SrPad_RunInverted(void)
{
    return g_GameWork.config.extraWalkRunCtrl != 0;
}

/* Pure remap step, shared with the host test. */
uint16_t SrPad_Remap(uint16_t raw)
{
    uint16_t pad = 0;
    int      i;

    for (i = 0; i < 16; i++)
    {
        if (raw & kPadRemap0[i])
            pad |= (uint16_t)(1u << i);
    }
    if (pad & SR_PAD_FWD)
        pad &= (uint16_t)~SR_PAD_BACK;
    if (pad & SR_PAD_RIGHT)
        pad &= (uint16_t)~SR_PAD_LEFT;
    return pad;
}

void SrPad_Tick(void)
{
    uint16_t raw = (uint16_t)(g_SrPad.latchHeld | g_SrPad.latchTap);
    uint16_t pad = SrPad_Remap(raw);

    g_SrPad.latchTap = 0;

    /* Player_Controller ~:11984 semantics: "Reverse" = run unless the run
     * button is held. Only the run button counts while inverted (a cancel-only
     * bind must not turn a run into a walk). */
    if (SrPad_RunInverted())
    {
        pad &= (uint16_t)~SR_PAD_RUN;
        if (!s_runHeld)
            pad |= SR_PAD_RUN;
    }

    g_SrPad.raw     = raw;
    g_SrPad.pad     = pad;
    g_SrPad.pressed = (uint16_t)(pad & ~g_SrPad.prevPad);
    g_SrPad.prevPad = pad;
    g_SrPad.rawEdge = (uint16_t)(raw & ~g_SrPad.prevRaw);
    g_SrPad.prevRaw = raw;
}

void SrPad_Prime(void)
{
    g_SrPad.prevRaw  = 0xFFFF;
    g_SrPad.prevPad  = 0xFFFF;
    g_SrPad.latchTap = 0;
}
