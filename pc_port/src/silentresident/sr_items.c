/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident: Jill's 8-slot inventory, the shared item box, the gun-side
 * inventory API control's FSM uses, and display metadata for ui.
 *
 * Mechanics follow the RE1 PC decomp: room_event_item_pickup 0x00451700
 * (AddItem incl. its decreasing-slotCount quirk), FUN_0044e1b0 0x0044e1b0
 * (CanAddItem), fire_consume_ammo_stack 0x0045a580 (reload), display_item_qty
 * 0x004645b0 (which slots show a count), message_item_name_lookup (unknown
 * names until CHECKed). Resident Doom main.zs / Resident Duke inventory.con
 * are the readable cross-checks. */

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "lang_text.h"
#include "sh_log.h"

#include <string.h>

#include "sr.h"
#include "sr_items_internal.h"

SrInventory g_SrInv;

void SrItems_NewGame(void)
{
    memset(&g_SrInv, 0, sizeof(g_SrInv));
    g_SrInv.equipped = -1;
    /* SH hands out the knife and Cybil's handgun through its own scripts (H14
     * converts them), so the only starting gear is the configured ribbons. */
    if (g_SrCfgStartRibbons > 0)
    {
        int n = g_SrCfgStartRibbons > SR_STACK_MAX ? SR_STACK_MAX : g_SrCfgStartRibbons;
        g_SrInv.slot[0].reId = SR_IT_INK_RIBBON;
        g_SrInv.slot[0].qty  = (uint8_t)n;
        g_SrInv.used         = 1;
    }
    SrMenu_ResetAll();
    SH_DBG("[SR] items: new game, ribbons=%d", g_SrInv.used ? g_SrInv.slot[0].qty : 0);
}

int SrItems_Find(int reId)
{
    int i;

    for (i = 0; i < g_SrInv.used && i < SR_INV_SLOTS; i++)
    {
        if (g_SrInv.slot[i].reId == reId)
            return i;
    }
    return -1;
}

int SrItems_CanAdd(int reId, int qty)
{
    int i;

    /* FUN_0044e1b0: a full inventory accepts ammo only if one existing stack
     * takes the whole pickup. */
    if (g_SrInv.used < SR_INV_SLOTS)
        return 1;
    if (SrTab_IsStackable(reId))
    {
        for (i = 0; i < g_SrInv.used; i++)
        {
            if (g_SrInv.slot[i].reId == reId && g_SrInv.slot[i].shId == 0 &&
                g_SrInv.slot[i].qty + qty < SR_STACK_MAX + 1)
                return 1;
        }
    }
    return 0;
}

int SrInv_AddCarried(int reId, int qty, int shId)
{
    int i;

    if (reId <= 0 || reId >= SR_RE_ITEM_COUNT)
        return 0;
    if (!SrItems_CanAdd(reId, qty))
        return 0;
    /* room_event_item_pickup 0x00451700: an ink ribbon pickup is always 3. */
    if (reId == SR_IT_INK_RIBBON)
        qty = 3;
    if (SrTab_IsStackable(reId) && shId == 0)
    {
        for (i = 0; i < g_SrInv.used; i++)
        {
            int merged;

            if (g_SrInv.slot[i].reId != reId || g_SrInv.slot[i].shId != 0)
                continue;
            merged = g_SrInv.slot[i].qty + qty;
            if (merged < SR_STACK_MAX + 1)
            {
                g_SrInv.slot[i].qty = (uint8_t)merged;
                return 1;
            }
            /* The decomp compares against a slot count that shrinks with i
             * and re-derives the remainder through a byte, so a late stack
             * can overflow; kept so stack behaviour matches RE1. */
            if (g_SrInv.used < SR_INV_SLOTS - i)
            {
                qty                 = (merged + 6) & 0xFF;
                g_SrInv.slot[i].qty = SR_STACK_MAX;
                break;
            }
        }
    }
    if (g_SrInv.used >= SR_INV_SLOTS)
        return 0;
    g_SrInv.slot[g_SrInv.used].reId  = (uint8_t)reId;
    g_SrInv.slot[g_SrInv.used].qty   = (uint8_t)qty;
    g_SrInv.slot[g_SrInv.used].shId  = (uint8_t)shId;
    g_SrInv.slot[g_SrInv.used].flags = 0;
    g_SrInv.used++;
    return 1;
}

int SrInv_BoxFree(void)
{
    int i;

    for (i = 0; i < SR_BOX_SLOTS; i++)
    {
        if (g_SrInv.box[i].reId == 0)
            return i;
    }
    return -1;
}

int SrInv_BoxPut(SrSlot s)
{
    int k = SrInv_BoxFree();

    if (k < 0 || s.reId == 0 || s.reId >= SR_RE_ITEM_COUNT)
        return 0;
    g_SrInv.box[k] = s;
    return 1;
}

int SrItems_Add(SrSlot s)
{
    if (s.reId == 0 || s.reId >= SR_RE_ITEM_COUNT)
        return 0;
    if (SrInv_AddCarried(s.reId, s.qty, s.shId))
        return 1;
    /* SH can award items while Jill's 8 slots are full (scripted pickups have
     * no "can't carry" branch), so the overflow goes to the box instead of
     * being lost. */
    if (SrInv_BoxPut(s))
    {
        SrMenu_Notice("\\i was sent\nto the item box.", SrItems_SlotName(&s));
        SH_DBG("[SR] items: inventory full, re=0x%02X sh=%d qty=%d -> box", s.reId, s.shId, s.qty);
        return 1;
    }
    SrMenu_Notice("You can't carry any more\nitems.", NULL);
    SH_DBG("[SR] items: inventory AND box full, re=0x%02X sh=%d dropped", s.reId, s.shId);
    return 0;
}

void SrItems_RemoveSlot(int k)
{
    int i;

    if (k < 0 || k >= g_SrInv.used)
        return;
    for (i = k; i < g_SrInv.used - 1; i++)
        g_SrInv.slot[i] = g_SrInv.slot[i + 1];
    g_SrInv.used--;
    memset(&g_SrInv.slot[g_SrInv.used], 0, sizeof(SrSlot));
    if (g_SrInv.equipped == k)
        g_SrInv.equipped = -1;
    else if (g_SrInv.equipped > k)
        g_SrInv.equipped--;
    if (g_SrMenu.selected >= 0 && g_SrMenu.selected >= g_SrInv.used)
        g_SrMenu.selected = (int8_t)(g_SrInv.used > 0 ? g_SrInv.used - 1 : 0);
}

void SrInv_SwapSlots(int a, int b)
{
    SrSlot t;

    if (a < 0 || b < 0 || a >= SR_INV_SLOTS || b >= SR_INV_SLOTS || a == b)
        return;
    t               = g_SrInv.slot[a];
    g_SrInv.slot[a] = g_SrInv.slot[b];
    g_SrInv.slot[b] = t;
    if (g_SrInv.equipped == a)
        g_SrInv.equipped = (int8_t)b;
    else if (g_SrInv.equipped == b)
        g_SrInv.equipped = (int8_t)a;
}

int SrInv_FindSh(int shId, int* where)
{
    int i;

    if (shId == 0)
        return -1;
    for (i = 0; i < g_SrInv.used; i++)
    {
        if (g_SrInv.slot[i].shId == shId)
        {
            if (where)
                *where = 0;
            return i;
        }
    }
    for (i = 0; i < SR_BOX_SLOTS; i++)
    {
        if (g_SrInv.box[i].reId != 0 && g_SrInv.box[i].shId == shId)
        {
            if (where)
                *where = 1;
            return i;
        }
    }
    return -1;
}

int SrInv_AnyKnife(void)
{
    int i;

    if (SrItems_Find(SR_IT_KNIFE) >= 0)
        return 1;
    for (i = 0; i < SR_BOX_SLOTS; i++)
    {
        if (g_SrInv.box[i].reId == SR_IT_KNIFE && g_SrInv.box[i].shId == 0)
            return 1;
    }
    return 0;
}

/* ---- gun support for control ------------------------------------------- */

static int EquippedReId(void)
{
    int k = g_SrInv.equipped;

    if (k < 0 || k >= g_SrInv.used)
        return 0;
    if (g_SrInv.slot[k].shId != 0)
        return 0;
    return g_SrInv.slot[k].reId;
}

int SrItems_EquippedReWeapon(void)
{
    switch (EquippedReId())
    {
        case SR_IT_KNIFE:   return SR_WPN_KNIFE;
        case SR_IT_BERETTA: return SR_WPN_BERETTA;
        case SR_IT_SHOTGUN: return SR_WPN_SHOTGUN;
        case SR_IT_PYTHON:
        case 0x05:          return SR_WPN_PYTHON;
        default:            return SR_WPN_NONE;
    }
}

int SrItems_EquippedQty(void)
{
    if (!EquippedReId())
        return 0;
    /* display_item_qty masks gun counts with 0x7f (bit 7 is a per-gun flag). */
    return g_SrInv.slot[g_SrInv.equipped].qty & 0x7F;
}

void SrItems_EquippedQtyDec(void)
{
    if (!EquippedReId())
        return;
    if ((g_SrInv.slot[g_SrInv.equipped].qty & 0x7F) > 0)
        g_SrInv.slot[g_SrInv.equipped].qty--;
}

/* The gun FSM speaks SR_WPN_*; those equal the RE item id for the Beretta and
 * the shotgun, and the Python is whichever Python item is equipped. */
static int GunItemForWeapon(int reWeaponId)
{
    int eq = EquippedReId();

    switch (reWeaponId)
    {
        case SR_WPN_BERETTA: return SR_IT_BERETTA;
        case SR_WPN_SHOTGUN: return SR_IT_SHOTGUN;
        case SR_WPN_PYTHON:  return (eq == SR_IT_PYTHON || eq == 0x05) ? eq : 0x05;
        default:             return 0;
    }
}

int SrItems_HasAmmoFor(int reWeaponId)
{
    int gun = GunItemForWeapon(reWeaponId);
    int ammo, i;

    if (gun == 0)
        return 0;
    /* 0x0045a530 held-ammo test: the PC build's ammo item is weaponId + 9. */
    ammo = gun + 9;
    for (i = 0; i < g_SrInv.used; i++)
    {
        if (g_SrInv.slot[i].reId == ammo && g_SrInv.slot[i].shId == 0 && g_SrInv.slot[i].qty > 0)
            return 1;
    }
    return 0;
}

int SrItems_ReloadEquipped(void)
{
    int gun = EquippedReId();
    int ammo, maxQty, best = -1, bestQty = 0, i;

    if (gun < SR_IT_BERETTA || gun > 0x05)
        return 0;
    /* fire_consume_ammo_stack 0x0045a580: largest stack wins (first on ties),
     * cap is the AMMO item's g_ItemMaxQty, and the equipped count is
     * overwritten, not added to (reload only runs on an empty gun). */
    ammo   = gun + 9;
    maxQty = SrTab_MaxQty(ammo);
    for (i = 0; i < g_SrInv.used; i++)
    {
        if (g_SrInv.slot[i].reId == ammo && g_SrInv.slot[i].shId == 0 && g_SrInv.slot[i].qty > bestQty)
        {
            best    = i;
            bestQty = g_SrInv.slot[i].qty;
        }
    }
    /* With no stack the decomp clears slot 0 (documented DC bug); RE never
     * reaches here without ammo because 0x0045a530 gates it, so refuse. */
    if (best < 0)
        return 0;
    if (maxQty < bestQty)
    {
        g_SrInv.slot[g_SrInv.equipped].qty = (uint8_t)maxQty;
        g_SrInv.slot[best].qty             = (uint8_t)(bestQty - maxQty);
        return 1;
    }
    g_SrInv.slot[g_SrInv.equipped].qty = (uint8_t)bestQty;
    SrItems_RemoveSlot(best);
    return 1;
}

/* ---- display metadata ---------------------------------------------------- */

const char* SrItems_NameForId(int reId)
{
    const SrReItem* it = SrTab_Item(reId);
    int             flag;

    if (!it)
        return "";
    flag = SrTab_ExamineFlag(reId);
    if (flag >= 0 && !(g_SrInv.examined & (1u << flag)))
        return it->unknownName;
    return it->name;
}

const char* SrItems_SlotName(const SrSlot* s)
{
    if (!s || s->reId == 0)
        return "";
    if (s->shId != 0)
    {
        const SrMapEntry* e = SrMap_Find(s->shId);
        if (e && e->display)
            return e->display;
    }
    return SrItems_NameForId(s->reId);
}

const char* SrMap_ShDesc(int shId)
{
    /* Two buffers so a caller can hold one result while asking for another. */
    static char buf[2][256];
    static int  which;
    const char* src;
    char*       out;
    int         idx = shId - 32;
    int         n   = 0;

    if (idx < 0 || idx > 226 - 32)
        return NULL;
    src = Pc_LangItemDesc(idx);
    if (src == NULL)
        src = g_ItemDescriptions[idx];
    if (src == NULL || src[0] == '\0')
        return NULL;
    which = (which + 1) & 1;
    out   = buf[which];
    for (; *src && n < (int)sizeof(buf[0]) - 1; src++)
    {
        unsigned char c = (unsigned char)*src;

        /* NTSC-J / non-Latin packs: the RE font is ASCII only. */
        if (c >= 0x80)
            return NULL;
        if (c == '\t' || c == '\r')
            continue;
        if (c == '_')
            c = ' ';
        else if (c == '[' || c == ']')
            c = '"';
        out[n++] = (char)c;
    }
    out[n] = '\0';
    return out;
}

const char* SrItems_SlotDesc(const SrSlot* s)
{
    const SrReItem* it;

    if (!s || s->reId == 0)
        return "";
    if (s->shId != 0)
    {
        const char* d = SrMap_ShDesc(s->shId);
        if (d)
            return d;
        /* The proxy's RE text would describe the wrong object. */
        return "Nothing important.";
    }
    it = SrTab_Item(s->reId);
    return it ? it->desc : "";
}

int SrItems_SlotIcon(const SrSlot* s, int* outSheet)
{
    if (outSheet)
        *outSheet = 0;
    if (!s || s->reId == 0)
        return -1;
    return SrTab_IconRow(s->reId, outSheet);
}

int SrItems_SlotShowsQty(const SrSlot* s)
{
    if (!s || s->reId == 0 || s->shId != 0)
        return 0;
    /* display_item_qty 0x004645b0: weapons/ammo 2..0x12 (not the knife) and
     * the ink ribbon. */
    return (s->reId >= SR_IT_BERETTA && s->reId < 0x13) || s->reId == SR_IT_INK_RIBBON;
}

const char* SrItems_IvmFile(const SrSlot* s)
{
    const SrReItem* it;

    if (!s || s->reId == 0)
        return NULL;
    it = SrTab_Item(s->reId);
    return it ? it->ivm : NULL;
}
