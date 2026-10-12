/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident: the SH side of items -- world pickups (H13), the
 * Inventory_AddSpecialItem funnel (H14), Player_ItemRemove (H15), key USE
 * through SH's item triggers, and the class-M mirror between RE slots and SH
 * items[]. This is the only items file that edits SH items[].
 *
 * Mirror rule: a class-M item (key/puzzle) lives in an RE slot AND in SH
 * items[] while carried, so every SH door trigger, has-item probe and script
 * removal keeps working unchanged; while it sits in the RE item box it is
 * absent from SH items[]. */

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/chara/chara.h"
#include "bodyprog/events/npc_main.h"
#include "bodyprog/gfx/map_effects.h"
#include "bodyprog/item_screens.h"
#include "bodyprog/items.h"
#include "bodyprog/map/map.h"
#include "bodyprog/math/fixed_point.h"
#include "bodyprog/player.h"
#include "bodyprog/savegame.h"
#include "bodyprog/sys/joy.h"
#include "psyq/abs.h"
#include "sh_log.h"

#include <string.h>

#include "sr.h"
#include "sr_items_internal.h"

/* Set while items itself calls Player_ItemRemove, so H15 does not treat a
 * boxing move as SH consuming the item. */
static int s_mirrorGuard;

/* ---- SH items[] helpers --------------------------------------------------- */

static int ShSlotCount(void)
{
    int n = g_SavegamePtr->inventorySlotCount;
    return n > INV_ITEM_COUNT_MAX ? INV_ITEM_COUNT_MAX : n;
}

int SrSh_Has(int shId)
{
    int i, n = ShSlotCount();

    for (i = 0; i < n; i++)
    {
        if (g_SavegamePtr->items[i].id_0 == (u8)shId && g_SavegamePtr->items[i].count_1 > 0)
            return 1;
    }
    return 0;
}

void SrSh_RemoveMirror(int shId)
{
    int guard = 0;

    s_mirrorGuard++;
    while (SrSh_Has(shId) && guard++ < INV_ITEM_COUNT_MAX)
        Player_ItemRemove((u8)shId, 1);
    s_mirrorGuard--;
}

void SrSh_AppendMirror(int shId)
{
    int k;

    if (SrSh_Has(shId))
        return;
    /* Inventory_AddSpecialItem's append without its pickedUp counters: the item
     * was already counted when it was first picked up. */
    k = g_SavegamePtr->inventorySlotCount;
    if (k < 0 || k >= INV_ITEM_COUNT_MAX)
    {
        for (k = 0; k < INV_ITEM_COUNT_MAX; k++)
        {
            if (g_SavegamePtr->items[k].id_0 == (u8)InvItemId_Empty)
                break;
        }
        if (k >= INV_ITEM_COUNT_MAX)
        {
            SH_DBG("[SR] items: SH items[] full, cannot re-append sh=%d", shId);
            return;
        }
    }
    g_SavegamePtr->items[k].id_0       = (u8)shId;
    g_SavegamePtr->items[k].count_1    = 1;
    g_SavegamePtr->inventorySlotCount = func_8004F190(g_SavegamePtr);
}

static int IsKeyId(int shId)
{
    return (shId >= InvItemId_LobbyKey && shId <= InvItemId_KeyOfAratron) ||
           shId == InvItemId_SewerExitKey || shId == InvItemId_KaufmannKey || shId == InvItemId_SafeKey ||
           shId == InvItemId_MotorcycleKey || shId == InvItemId_BirdCageKey;
}

static void ReconcileExcept(int pendingSh)
{
    u8  ids[INV_ITEM_COUNT_MAX];
    int nIds = 0, i, n;

    /* SH decides whether a class-M item is carried; RE keeps its slot order. */
    for (i = g_SrInv.used - 1; i >= 0; i--)
    {
        int sh = g_SrInv.slot[i].shId;
        if (sh != 0 && sh != pendingSh && !SrSh_Has(sh))
        {
            SH_DBG("[SR] items: reconcile drops carried sh=%d (gone from SH)", sh);
            SrItems_RemoveSlot(i);
        }
    }
    n = ShSlotCount();
    for (i = 0; i < n; i++)
    {
        u8 id = g_SavegamePtr->items[i].id_0;
        if (id != (u8)InvItemId_Empty && g_SavegamePtr->items[i].count_1 > 0 && SrMap_Class(id) == SR_CLS_M)
            ids[nIds++] = id;
    }
    for (i = 0; i < nIds; i++)
    {
        const SrMapEntry* e = SrMap_Find(ids[i]);
        int               where = 0;
        int               k     = SrInv_FindSh(ids[i], &where);

        if (k >= 0 && where == 0)
            continue;
        if (k >= 0 && where == 1)
        {
            /* SH holds it, so it is carried: pull the box record out. */
            if (SrInv_AddCarried(e->reId, 1, ids[i]))
                memset(&g_SrInv.box[k], 0, sizeof(SrSlot));
            else
                SrSh_RemoveMirror(ids[i]);
            continue;
        }
        if (!SrInv_AddCarried(e->reId, 1, ids[i]))
        {
            SrSlot s;

            s.reId  = e->reId;
            s.qty   = 1;
            s.shId  = ids[i];
            s.flags = 0;
            if (SrInv_BoxPut(s))
            {
                SrSh_RemoveMirror(ids[i]);
                SrMenu_Notice("\\i was sent\nto the item box.", e->display);
            }
        }
        SH_DBG("[SR] items: reconcile adopted sh=%d", ids[i]);
    }
}

void SrItems_Reconcile(void)
{
    if (!Sr_Active())
        return;
    ReconcileExcept(0);
}

int SrSh_ItemUse(int shId)
{
    #define playerChara g_SysWork.playerWork.player
    #define playerExtra g_SysWork.playerWork.extra
    int i;

    /* Inventory_ItemUse 0x8004E6D4. Its trigger arrays were filled by the last
     * gameplay Event_Update and survive because SR menus skip Event_Update. */
    if (g_SavegamePtr->mapIdx == MapIdx_MAP6_S04)
    {
        /* JAP1+ @bugfix kept: the Aglaophotis only works on Cybil. */
        if (g_SysWork.npcs[0].model.charaId == Chara_MonsterCybil &&
            !Math_Distance2dCheck(&playerChara.position, &g_SysWork.npcs[0].position, Q12(0.7f)) &&
            ABS(playerChara.position.vy - g_SysWork.npcs[0].position.vy) < Q12(0.3f) &&
            playerExtra.state == PlayerState_None && shId == InvItemId_UnknownLiquid)
        {
            Game_TurnFlashlightOn();
            Savegame_EventFlagSet(EventFlag_448);
            return 1;
        }
        return 0;
    }
    for (i = 0; i < 5 && g_ItemTriggerItemIds[i] != NO_VALUE; i++)
    {
        if (g_ItemTriggerItemIds[i] == shId)
        {
            Game_TurnFlashlightOn();
            playerExtra.lastUsedItem = (e_InvItemId)g_ItemTriggerItemIds[i];
            return 1;
        }
    }
    return 0;
    #undef playerChara
    #undef playerExtra
}

int SrSh_CanOpenMap(void)
{
    return HAS_MAP(g_SavegamePtr->paperMapIdx) != 0;
}

void SrSh_OpenMap(void)
{
    SysWork_StateSetNext(SysState_MapScreen);
}

/* ---- H14 / H15 --------------------------------------------------------------- */

static int IsMeleeDuplicate(int shId)
{
    return shId == InvItemId_SteelPipe || shId == InvItemId_Hammer || shId == InvItemId_Katana ||
           shId == InvItemId_Axe || shId == InvItemId_KitchenKnife;
}

static void AddConverted(const SrMapEntry* e, int count)
{
    SrSlot s;
    int    n;

    s.reId  = e->reId;
    s.shId  = 0;
    s.flags = 0;
    switch (e->qtyRule)
    {
        case SR_QTY_ONE:
            /* Herbs and sprays never stack: one slot per unit. */
            n = count > 0 ? count : 1;
            while (n-- > 0)
            {
                s.qty = 1;
                if (!SrItems_Add(s))
                    break;
            }
            return;
        case SR_QTY_MAX:
            s.qty = (uint8_t)SrTab_MaxQty(e->reId);
            SrItems_Add(s);
            return;
        default:
            if (SrTab_IsWeapon(e->reId))
            {
                int cap = SrTab_MaxQty(e->reId);
                s.qty   = (uint8_t)(count > cap ? cap : (count < 0 ? 0 : count));
                SrItems_Add(s);
                return;
            }
            n = count;
            /* An oversized ammo award becomes several capped stacks. */
            while (n > 0)
            {
                s.qty = (uint8_t)(n > SR_STACK_MAX ? SR_STACK_MAX : n);
                n -= s.qty;
                if (!SrItems_Add(s))
                    break;
            }
            return;
    }
}

int Sr_OnShItemAdded(uint8_t shId, uint8_t count)
{
    const SrMapEntry* e;

    if (!Sr_Active())
        return 0;
    e = SrMap_Find(shId);
    if (!e || e->cls == SR_CLS_NONE || e->cls == SR_CLS_S)
        return 0;
    if (e->cls == SR_CLS_C)
    {
        if (e->reId == SR_IT_KNIFE && IsMeleeDuplicate(shId) && SrInv_AnyKnife())
        {
            SH_DBG("[SR] items: sh=%d melee duplicate, nothing granted", shId);
            return 1;
        }
        AddConverted(e, count);
        SH_DBG("[SR] items: sh=%d x%d -> re=0x%02X", shId, count, e->reId);
        ReconcileExcept(0);
        return 1;
    }

    /* Class M. */
    if (SrInv_FindSh(shId, NULL) < 0)
    {
        if (!SrInv_AddCarried(e->reId, 1, shId))
        {
            SrSlot s;

            s.reId  = e->reId;
            s.qty   = 1;
            s.shId  = shId;
            s.flags = 0;
            if (SrInv_BoxPut(s))
            {
                /* Boxed mirrors are absent from SH items[]: skip the append. */
                SrMenu_Notice("\\i was sent\nto the item box.", e->display);
                SH_DBG("[SR] items: sh=%d -> item box (inventory full)", shId);
                ReconcileExcept(0);
                return 1;
            }
            /* Never lose a key: SH keeps it and a later reconcile adopts it. */
            SrMenu_Notice("You can't carry any more\nitems.", NULL);
            return 0;
        }
    }
    SH_DBG("[SR] items: sh=%d mirrored as re=0x%02X", shId, e->reId);
    /* The vanilla append runs after this hook returns, so this id is not in
     * SH items[] yet. */
    ReconcileExcept(shId);
    return 0;
}

void Sr_OnShItemRemoved(uint8_t shId, uint8_t count)
{
    int i;

    (void)count;
    if (!Sr_Active() || s_mirrorGuard)
        return;
    if (SrMap_Class(shId) != SR_CLS_M || SrSh_Has(shId))
        return;
    for (i = 0; i < g_SrInv.used; i++)
    {
        if (g_SrInv.slot[i].shId == shId)
        {
            const char* name = SrItems_SlotName(&g_SrInv.slot[i]);

            SH_DBG("[SR] items: SH consumed sh=%d, dropping RE slot %d", shId, i);
            if (IsKeyId(shId))
                SrMenu_NoticeKind(SR_PROMPT_KEYUSED, "You have used\nthe \\i.", name);
            SrItems_RemoveSlot(i);
            break;
        }
    }
    ReconcileExcept(0);
}

/* ---- H13: world pickup ----------------------------------------------------------- */

enum
{
    SR_TAKE_START  = 0,
    SR_TAKE_PROMPT = 1,
    SR_TAKE_NOTICE = 2
};

static struct
{
    int     shId, count, flag;
    uint8_t serial;
} s_take;

static void TakeExit(void)
{
    g_MapOverlayHdr.playerControlUnfreeze(false);
    SysWork_StateSetNext(SysState_Gameplay);
    /* The confirming press must not re-trigger the pickup event this frame. */
    g_Controller0->clickedBtnFlags = 0;
    SrCore_ReleaseWorld();
    SrPad_Prime();
}

int Sr_ItemTake(int32_t itemId, int32_t itemCount, int32_t eventFlagIdx, int32_t mapMsgIdx)
{
    const SrMapEntry* e;

    (void)mapMsgIdx;
    if (!Sr_Active())
        return 0;

    switch (g_SysWork.sysStateSteps[1])
    {
        case SR_TAKE_START:
        {
            SrSlot s;
            int    canCarry = 1;

            /* Event_ItemTake 0x800877B8 step 0. */
            g_MapOverlayHdr.playerControlFreeze();
            s_take.shId   = itemId;
            s_take.count  = itemCount;
            s_take.flag   = eventFlagIdx;
            s_take.serial = g_SrPromptResult.serial;
            e             = SrMap_Find(itemId);

            if (e && e->cls == SR_CLS_C && e->reId == SR_IT_KNIFE && IsMeleeDuplicate(itemId) && SrInv_AnyKnife())
            {
                /* RE has one melee weapon: take it off the floor for nothing. */
                Savegame_EventFlagSet(eventFlagIdx);
                SrMenu_Notice("Jill doesn't need it.", NULL);
                g_SysWork.sysStateSteps[1] = SR_TAKE_NOTICE;
                SH_DBG("[SR] pickup: sh=%d melee duplicate auto-taken", itemId);
                break;
            }
            memset(&s, 0, sizeof(s));
            if (e && (e->cls == SR_CLS_C || e->cls == SR_CLS_M))
            {
                s.reId = e->reId;
                s.qty  = (uint8_t)(e->qtyRule == SR_QTY_MAX ? SrTab_MaxQty(e->reId)
                                   : e->qtyRule == SR_QTY_ONE ? 1
                                   : (itemCount > SR_STACK_MAX ? SR_STACK_MAX : itemCount));
                s.shId = e->cls == SR_CLS_M ? (uint8_t)itemId : 0;
                canCarry = SrItems_CanAdd(s.reId, s.qty);
            }
            else
            {
                /* Class S (flashlight/radio) or unmapped: shown under SH's id
                 * through a look-alike proxy, never limited by Jill's slots. */
                s.reId = (e && e->reId) ? e->reId : 0x4D;
                s.shId = (uint8_t)itemId;
            }
            SrMenu_BeginPickup(s, canCarry);
            g_SysWork.sysStateSteps[1] = SR_TAKE_PROMPT;
            SH_DBG("[SR] pickup: sh=%d x%d flag=%d re=0x%02X canCarry=%d", itemId, itemCount, eventFlagIdx,
                   s.reId, canCarry);
            break;
        }

        case SR_TAKE_PROMPT:
            break;

        default:
            break;
    }

    if (Sr_RunMenuFrame())
        return 1;

    if (g_SysWork.sysStateSteps[1] == SR_TAKE_PROMPT)
    {
        int taken = 0;

        e = SrMap_Find(s_take.shId);
        if (g_SrPromptResult.serial != s_take.serial && g_SrPromptResult.kind == SR_PROMPT_TAKE &&
            g_SrPromptResult.yes)
        {
            int cls = e ? e->cls : SR_CLS_S;
            int ok  = 1;

            if (cls == SR_CLS_C || cls == SR_CLS_M)
                ok = SrItems_CanAdd(e->reId, e->qtyRule == SR_QTY_COUNT ? s_take.count : 1);
            if (ok)
            {
                /* Through the SH funnel so the pickup counters and the results
                 * screen stay right; H14 converts the item. */
                Savegame_EventFlagSet(s_take.flag);
                Inventory_AddSpecialItem((u8)s_take.shId, (u8)s_take.count);
                taken = 1;
            }
            else
                SrMenu_Notice("You can't carry any more\nitems.", NULL);
        }
        if (!taken)
            Savegame_EventFlagClear(s_take.flag);
        SH_DBG("[SR] pickup: sh=%d %s", s_take.shId, taken ? "taken" : "left");
    }
    TakeExit();
    memset(&s_take, 0, sizeof(s_take));
    return 1;
}
