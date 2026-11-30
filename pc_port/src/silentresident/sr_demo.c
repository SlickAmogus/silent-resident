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
#include "pc_config.h"
#include "fmv/fmv_player.h"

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

/* RE1's Capcom logo (Movie/capcom.avi, Cinepak) ahead of the Konami logo. Only
 * ffmpeg decodes Cinepak, so without it the boot goes on without the logo. */
void Sr_PlayBootLogo(void)
{
    extern int g_PcFmvClockDiscard;
    char       path[512];

    if (!Sr_Active() || g_PcConfig.skipIntros)
        return;
    if (!SrData_ResolvePath("Movie/capcom.avi", path, sizeof(path)))
    {
        SH_DBG("[SR] boot logo: Movie/capcom.avi not found under the RE1 data");
        return;
    }
    if (FMV_PlayFile(path) == 0)
        g_PcFmvClockDiscard = 1;
    else
        SH_DBG("[SR] boot logo: %s did not play (ffmpeg missing or decode failed)", path);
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

    /* Five carried, three free: the basement leg (no item box there) needs
     * the storeroom key, the alcohol and the lighter at once. The ribbons wait
     * in the box beside the typewriter. */
    memset(g_SrInv.slot, 0, sizeof(g_SrInv.slot));
    demo_slot(&g_SrInv.slot[n++], SR_IT_BERETTA, 15);
    demo_slot(&g_SrInv.slot[n++], SR_IT_CLIP, 30);
    demo_slot(&g_SrInv.slot[n++], SR_IT_SHOTGUN, 6);
    demo_slot(&g_SrInv.slot[n++], SR_IT_SHELLS, 14);
    demo_slot(&g_SrInv.slot[n++], SR_IT_GREEN_HERB, 1);
    g_SrInv.used     = (uint8_t)n;
    g_SrInv.equipped = 0;

    memset(g_SrInv.box, 0, sizeof(g_SrInv.box));
    demo_slot(&g_SrInv.box[b++], SR_IT_GREEN_HERB, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_GREEN_HERB, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_RED_HERB, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_FAID_SPRAY, 1);
    demo_slot(&g_SrInv.box[b++], SR_IT_CLIP, 30);
    demo_slot(&g_SrInv.box[b++], SR_IT_SHELLS, 14);
    demo_slot(&g_SrInv.box[b++], SR_IT_INK_RIBBON, ribbons > SR_STACK_MAX ? SR_STACK_MAX : ribbons);

    /* The hospital maps are picked up in the normal hospital (map3_s00/s01),
     * which the demo skips, and without them the Otherworld floors have no
     * map at all. Paper maps 16 and 17 and what picking them up adds
     * (bodyprog_80085D78.c:1212-1221); the pickup flags keep the normal
     * hospital (map3_s06) from offering them again. */
    if (g_SavegamePtr != NULL)
    {
        g_SavegamePtr->paperMapFlags |= (1 << 16) | (1 << 17) | (1 << 18) | (1 << 19) | (1 << 20) | (1 << 21) |
                                        (1 << 22) | (1 << 23);
        Savegame_EventFlagSet(EventFlag_M3S00_PickupMap);
        Savegame_EventFlagSet(EventFlag_M3S01_PickupMap);
    }

    SrCtl_SyncWeaponModel();
    SH_DBG("[SR] demo: Otherworld hospital loadout, %d carried, %d boxed, Beretta equipped, hospital maps", n, b);
}
