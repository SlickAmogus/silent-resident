/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident: the SH save point as an RE station (hook H16, top of
 * SysState_SaveMenu_Update step 0). RE1 rooms pair a typewriter with an item
 * box, so every SH notebook offers both: ITEM BOX opens the shared box,
 * TYPEWRITER asks for an INK RIBBON (check_typewriter 0x0041bed0: gm31 with a
 * ribbon, gm30 without) and on Yes spends one and lets the vanilla SH save
 * screen run (handoff: the native save menu is the accepted fallback until the
 * RE 8-row screen lands in M4). The first visit to each save location also
 * yields INK RIBBON x3, SH having no ribbon pickups of its own. */

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/events/bodyprog_data_800A99B4.h"
#include "bodyprog/memcard.h"
#include "bodyprog/savegame.h"
#include "bodyprog/sys/joy.h"
#include "sh_log.h"

#include "sr.h"
#include "sr_items_internal.h"

#define SR_GM30 "\nIt's an old typewriter.\fIf I had an INK RIBBON, I\ncould save my progress..."
#define SR_GM31 "You can save your progress\nwith this.\fWill you use\nthe INK RIBBON?"

enum
{
    SR_ST_ENTER  = 0,
    SR_ST_GRANT  = 1, /* "You found an INK RIBBON." on screen */
    SR_ST_CHOOSE = 2, /* ITEM BOX / TYPEWRITER */
    SR_ST_BOX    = 3,
    SR_ST_RIBBON = 4, /* gm31 yes/no or gm30 notice */
    SR_ST_SAVE   = 5, /* ribbon spent: vanilla save screen owns the state */
    SR_ST_LEAVE  = 6  /* answered No: let any message finish, then gameplay */
};

static struct
{
    uint8_t  stage;
    uint8_t  serial;
    uint32_t lastFrame;
} s_st;

static void StationLeave(void)
{
    /* Vanilla's "No": straight back to gameplay. The confirming press must not
     * re-fire the notebook event on the frame Event_Update runs again. */
    SysWork_StateSetNext(SysState_Gameplay);
    g_Controller0->clickedBtnFlags = 0;
    SrCore_ReleaseWorld();
    SrPad_Prime();
    s_st.stage = SR_ST_ENTER;
}

static int NewResult(int kind)
{
    return g_SrPromptResult.serial != s_st.serial && g_SrPromptResult.kind == kind;
}

int Sr_SavePointUpdate(void)
{
    int loc;

    if (!Sr_Active())
        return 0;
    /* Debug pause-combo saves carry location 0; they stay a dev tool. */
    if (g_MapEventParam == 0)
        return 0;
    /* H16 runs every frame of step 0; a gap in frames means a fresh visit. */
    if (s_st.lastFrame + 1 != g_SrFrame && s_st.lastFrame != g_SrFrame)
        s_st.stage = SR_ST_ENTER;
    s_st.lastFrame = g_SrFrame;

    switch (s_st.stage)
    {
        case SR_ST_ENTER:
            s_st.serial = g_SrPromptResult.serial;
            loc         = (int)g_MapEventParam;
            if (loc > 0 && loc < 32 && !(g_SrInv.ribbonLocBits & (1u << loc)))
            {
                SrSlot s;

                g_SrInv.ribbonLocBits |= 1u << loc;
                s.reId  = SR_IT_INK_RIBBON;
                s.qty   = 3;
                s.shId  = 0;
                s.flags = 0;
                SrItems_Add(s);
                SrMenu_Notice("You found an \\i.", "INK RIBBON");
                SH_DBG("[SR] station: first visit loc=%d, INK RIBBON x3", loc);
                s_st.stage = SR_ST_GRANT;
            }
            else
                s_st.stage = SR_ST_CHOOSE;
            if (s_st.stage == SR_ST_CHOOSE)
            {
                s_st.serial = g_SrPromptResult.serial;
                SrMenu_Prompt(SR_PROMPT_STATION, "", NULL);
            }
            break;

        case SR_ST_GRANT:
            if (Sr_RunMenuFrame())
                return 1;
            s_st.serial = g_SrPromptResult.serial;
            SrMenu_Prompt(SR_PROMPT_STATION, "", NULL);
            s_st.stage = SR_ST_CHOOSE;
            break;

        case SR_ST_CHOOSE:
            if (!NewResult(SR_PROMPT_STATION))
                break;
            s_st.serial = g_SrPromptResult.serial;
            if (g_SrPromptResult.yes)
            {
                SrMenu_OpenBox();
                s_st.stage = SR_ST_BOX;
            }
            else
            {
                if (SrItems_Find(SR_IT_INK_RIBBON) >= 0)
                    SrMenu_Prompt(SR_PROMPT_RIBBON, SR_GM31, NULL);
                else
                    SrMenu_Prompt(SR_PROMPT_NORIBBON, SR_GM30, NULL);
                s_st.stage = SR_ST_RIBBON;
            }
            break;

        case SR_ST_BOX:
            if (Sr_RunMenuFrame())
                return 1;
            StationLeave();
            return 1;

        case SR_ST_RIBBON:
            if (!NewResult(SR_PROMPT_RIBBON) && !NewResult(SR_PROMPT_NORIBBON))
                break;
            s_st.serial = g_SrPromptResult.serial;
            if (g_SrPromptResult.kind == SR_PROMPT_RIBBON && g_SrPromptResult.yes)
            {
                int k = SrItems_Find(SR_IT_INK_RIBBON);

                if (k >= 0)
                {
                    /* Commit (upstream): one ribbon per save. */
                    if (g_SrInv.slot[k].qty > 0)
                        g_SrInv.slot[k].qty--;
                    if (g_SrInv.slot[k].qty == 0)
                        SrItems_RemoveSlot(k);
                    g_SrInv.saveCounter = (uint16_t)(g_SrInv.saveCounter < 99 ? g_SrInv.saveCounter + 1 : 99);
                    /* The ribbon question replaces SH's own first-visit "save?" prompt. */
                    Savegame_EventFlagSet(EventFlag_SeenSaveScreen);
                    SrCore_ReleaseWorld();
                    SrPad_Prime();
                    g_Controller0->clickedBtnFlags = 0;
                    s_st.stage = SR_ST_SAVE;
                    SH_DBG("[SR] station: INK RIBBON used, handing over to the SH save screen");
                    return 0;
                }
            }
            s_st.stage = SR_ST_LEAVE;
            /* fall through */

        case SR_ST_LEAVE:
            if (Sr_RunMenuFrame())
                return 1;
            StationLeave();
            return 1;

        case SR_ST_SAVE:
        default:
            return 0;
    }

    Sr_RunMenuFrame();
    return 1;
}
