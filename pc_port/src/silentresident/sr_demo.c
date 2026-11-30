/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident demo (config sr_demo, default 1): New Game drops Jill into
 * Room 302 of the Otherworld hospital (map3_s03), its save room, flashlight
 * on, with an RE loadout. The config's own start map is left untouched; the
 * demo only overrides it for the New Game it starts. */

#include <stdio.h>
#include <string.h>

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/savegame.h"
#include "sh_log.h"

#include "sr.h"

/* map3_s03 point 26: the landing of Room 302's only door, two steps from the
 * save notebook (work/recon_demo_sh.md 2). */
#define SR_DEMO_MAP   "map3_s03"
#define SR_DEMO_POINT 26

int Sr_DemoActive(void)
{
    return Sr_Active() && g_SrCfgDemo;
}

int Sr_DemoMapName(char* out, int outSize)
{
    if (!Sr_DemoActive() || out == NULL || outSize <= 0)
        return 0;
    snprintf(out, (size_t)outSize, "%s", SR_DEMO_MAP);
    return 1;
}

int Sr_DemoSpawnPoint(void)
{
    if (!Sr_DemoActive() || g_SavegamePtr == NULL || g_SavegamePtr->mapIdx != MapIdx_MAP3_S03)
        return -1;
    return SR_DEMO_POINT;
}

static void demo_slot(SrSlot* s, int reId, int qty)
{
    memset(s, 0, sizeof(*s));
    s->reId = (uint8_t)reId;
    s->qty  = (uint8_t)qty;
}

void Sr_DemoGear(void)
{
    int ribbons = g_SrCfgStartRibbons > 0 ? g_SrCfgStartRibbons : 3;
    int n = 0, b = 0;

    if (!Sr_DemoActive())
        return;

    /* Six carried, two slots free for the hospital's keys and pickups. */
    memset(g_SrInv.slot, 0, sizeof(g_SrInv.slot));
    demo_slot(&g_SrInv.slot[n++], SR_IT_BERETTA, 15);
    demo_slot(&g_SrInv.slot[n++], SR_IT_CLIP, 30);
    demo_slot(&g_SrInv.slot[n++], SR_IT_SHOTGUN, 6);
    demo_slot(&g_SrInv.slot[n++], SR_IT_SHELLS, 14);
    demo_slot(&g_SrInv.slot[n++], SR_IT_GREEN_HERB, 1);
    demo_slot(&g_SrInv.slot[n++], SR_IT_INK_RIBBON, ribbons > SR_STACK_MAX ? SR_STACK_MAX : ribbons);
    g_SrInv.used     = (uint8_t)n;
    g_SrInv.equipped = 0;

    memset(g_SrInv.box, 0, sizeof(g_SrInv.box));
    demo_slot(&g_SrInv.box[b++], SR_IT_GREEN_HERB, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_GREEN_HERB, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_RED_HERB, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_FAID_SPRAY, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_CLIP, 30);
    demo_slot(&g_SrInv.box[b++], SR_IT_SHELLS, 14);

    SrCtl_SyncWeaponModel();
    SH_DBG("[SR] demo: Otherworld hospital loadout, %d carried, %d boxed, Beretta equipped", n, b);
}
