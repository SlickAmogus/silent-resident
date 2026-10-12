/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident: all RE menu LOGIC -- status screen (USE/CHECK/COMBINE),
 * item box, prompts, item viewer timing, heal sweep and ECG animation. ui only
 * draws g_SrMenu/g_SrInv; this file never touches GL.
 *
 * Sources: RE1 PC decomp MainMenu.cpp (menu_item_use_item 0x00401070,
 * menu_item_use_heal 0x00401260, menu_item_check_combine 0x00401960,
 * menu_item_apply_combine 0x00401b00, combine effects 0x00401bf0..0x00401da0,
 * menu_itembox_interaction 0x004941f0, open_itembox 0x0041b990), with the
 * tick structure of Resident Doom main.zs MovePlayer/MenuVisualStep/StatusStep
 * /BoxStep/ItemViewStep and Resident Duke status.con (Duke wins on conflicts). */

#include "game.h"
#include "sh_log.h"

#include <stdlib.h>
#include <string.h>

#include "sr.h"
#include "sr_items_internal.h"

SrMenu         g_SrMenu;
SrPromptResult g_SrPromptResult;

/* RE global messages (Globals.cpp s_gmNN, 0x004bfc58), as ASCII for the ui
 * message engine: "\\i" = item name in green, '\n' line, '\f' page. */
#define SR_GM00 "Will you take\nthe \\i?"
#define SR_GM02 "You can't carry any more\nitems."
#define SR_GM03 "You have used\nthe \\i."
#define SR_GM07 "This key is useless now.\nDiscard?"
#define SR_GM48 "\\i loaded."
#define SR_GM50 "Too dangerous to mix here."
#define SR_GM53 "Will you mix the herbs?"
#define SR_GM54 "Mixing these does not seem\nto work."
#define SR_GM56 "You can't use it here."
#define SR_GM62 "You don't need to use this\nitem at the moment."
#define SR_MOVE "Will you move the items?" /* upstream text; the decomp's move prompt is a sprite */

/* menu_item_use_item: failure message = 0xf7 + category -> gm55..gm62. */
static const char* const kUseFail[10] = {
    "You can't use this alone.",                         /* gm55: ammo */
    SR_GM56,                                             /* gm56 */
    "This chemical can be mixed\nwith other chemicals.", /* gm57 */
    SR_GM56, SR_GM56, SR_GM56, SR_GM56,                  /* gm58..gm61 */
    SR_GM62,                                             /* gm62: healables */
    SR_GM56, SR_GM56
};

/* The ui message engine may keep the pointers we pass, so the live text and
 * item name are owned here until the next message replaces them. */
static char s_msgText[160];
static char s_msgName[40];

#define SR_NOTICE_QUEUE 4
static struct
{
    uint8_t kind; /* NOTICE or KEYUSED: both are dismiss-only streams */
    char    text[160];
    char    name[40];
} s_noticeQ[SR_NOTICE_QUEUE];
static int s_noticeCount;

static uint8_t s_viewMsgStarted; /* pickup viewer: prompt text issued at step 64 */
static uint8_t s_viewDesc;       /* CHECK viewer: description message running */
static uint8_t s_pickupCanCarry;

static void CopyStr(char* dst, size_t n, const char* src)
{
    if (!src)
        src = "";
    strncpy(dst, src, n - 1);
    dst[n - 1] = '\0';
}

static void StartMsg(const char* text, const char* name, int yesNo)
{
    CopyStr(s_msgText, sizeof(s_msgText), text);
    CopyStr(s_msgName, sizeof(s_msgName), name);
    SrUi_MsgText(s_msgText, s_msgName, yesNo);
}

static void StartNextNotice(void)
{
    if (s_noticeCount <= 0 || g_SrMenu.promptKind != SR_PROMPT_NONE || g_SrMenu.viewerMode != 0)
        return;
    g_SrMenu.promptKind = s_noticeQ[0].kind;
    StartMsg(s_noticeQ[0].text, s_noticeQ[0].name, 0);
    s_noticeCount--;
    memmove(&s_noticeQ[0], &s_noticeQ[1], sizeof(s_noticeQ[0]) * (size_t)s_noticeCount);
}

void SrMenu_NoticeKind(int kind, const char* text, const char* itemName)
{
    if (s_noticeCount >= SR_NOTICE_QUEUE)
    {
        SH_DBG("[SR] menu: notice queue full, dropped \"%s\"", text ? text : "");
        return;
    }
    s_noticeQ[s_noticeCount].kind = (uint8_t)kind;
    CopyStr(s_noticeQ[s_noticeCount].text, sizeof(s_noticeQ[0].text), text);
    CopyStr(s_noticeQ[s_noticeCount].name, sizeof(s_noticeQ[0].name), itemName);
    s_noticeCount++;
    StartNextNotice();
}

void SrMenu_Notice(const char* text, const char* itemName)
{
    SrMenu_NoticeKind(SR_PROMPT_NOTICE, text, itemName);
}

void SrMenu_Prompt(int kind, const char* text, const char* itemName)
{
    g_SrMenu.promptKind = (uint8_t)kind;
    g_SrMenu.actionMenu = 0;
    if (kind == SR_PROMPT_STATION)
    {
        CopyStr(s_msgText, sizeof(s_msgText), text);
        SrUi_MsgChoice(s_msgText, "ITEM BOX", "TYPEWRITER");
        return;
    }
    StartMsg(text, itemName,
             kind == SR_PROMPT_TAKE || kind == SR_PROMPT_MIX || kind == SR_PROMPT_MOVE ||
             kind == SR_PROMPT_DISCARD || kind == SR_PROMPT_RIBBON);
}

void SrMenu_ResetAll(void)
{
    memset(&g_SrMenu, 0, sizeof(g_SrMenu));
    g_SrMenu.combineFrom = -1;
    g_SrMenu.ecgSweep     = 132;
    g_SrMenu.ecgSecondary = 132;
    s_noticeCount         = 0;
    s_viewMsgStarted      = 0;
    s_viewDesc            = 0;
    if (SrUi_MsgActive())
        SrUi_MsgClose();
}

int SrItems_MenuOpen(void)
{
    return g_SrMenu.statusOpen || g_SrMenu.boxOpen || g_SrMenu.promptKind != SR_PROMPT_NONE ||
           g_SrMenu.fadeMode != 0 || g_SrMenu.viewerMode != 0 || g_SrMenu.saveState != 0 ||
           s_noticeCount > 0;
}

/* ---- item viewer ---------------------------------------------------------- */

static void StartItemView(SrSlot s, int mode)
{
    g_SrMenu.viewerMode = (uint8_t)mode;
    g_SrMenu.viewerStep = 0;
    g_SrMenu.viewerExit = 0;
    g_SrMenu.viewerSlot = s;
    s_viewMsgStarted    = 0;
    s_viewDesc          = 0;
}

void SrMenu_BeginPickup(SrSlot s, int canCarry)
{
    /* BeginPickup (upstream) / FUN_0044e1b0 mode 3: decide sound, then the
     * viewer intro with the take or can't-carry stream at its end. */
    SrAudio_Play(SR_SFX_DECIDE);
    s_pickupCanCarry    = (uint8_t)(canCarry != 0);
    g_SrMenu.promptKind = canCarry ? SR_PROMPT_TAKE : SR_PROMPT_NOTICE;
    StartItemView(s, 2);
}

/* ---- inventory edits used by several actions ------------------------------ */

/* rearrange_item_slots: compact away slots whose id became 0. */
static void Compact(void)
{
    int i;

    for (i = g_SrInv.used - 1; i >= 0; i--)
    {
        if (g_SrInv.slot[i].reId == 0)
            SrItems_RemoveSlot(i);
    }
}

static void SyncAfterMenu(void)
{
    SrCtl_SyncWeaponModel();
}

static void CloseStatusNow(void)
{
    g_SrMenu.statusOpen    = 0;
    g_SrMenu.boxOpen       = 0;
    g_SrMenu.boxState      = 0;
    g_SrMenu.actionMenu    = 0;
    g_SrMenu.actionClosing = 0;
    g_SrMenu.combineFrom   = -1;
    g_SrMenu.fade          = 0;
    g_SrMenu.fadeMode      = 0;
    g_SrMenu.menuClosing   = 0;
    SyncAfterMenu();
}

/* ---- heal (menu_item_use_heal 0x00401260) --------------------------------- */

static int HealUse(int k)
{
    SrSlot* s     = &g_SrInv.slot[k];
    int     heal  = SrTab_Heal(s->reId);
    int     maxHp = g_SrPlayer.maxHp > 0 ? g_SrPlayer.maxHp : SR_MAX_HP;
    int     hp    = g_SrPlayer.hp;
    int     used = 0, healed = 0, cured = 0;

    if (heal == 0)
        return 0;
    if ((heal & 0x0F) != 0 && hp < maxHp)
    {
        int amount = heal & 0x0F;

        used = healed = 1;
        if (amount == 1)
            hp += maxHp / 3;
        else if (amount == 2)
            hp += (maxHp * 2) / 3;
        else if (amount == 3)
            hp = maxHp;
        if (hp > maxHp)
            hp = maxHp;
    }
    /* High nibble cures: 0x10 the yawn poison, 0x20 the common poison. SH has
     * no poison source, so any poison flag counts as the curable one. */
    if ((heal & 0xF0) != 0 && g_SrPlayer.poison)
    {
        g_SrPlayer.poison = 0;
        used = cured = 1;
    }
    if (!used)
        return 0;
    if (healed)
        SrCtl_SetHp(hp);
    /* Case 2/3 heal sweep colour: green heal, white heal+cure, blue cure only. */
    g_SrMenu.healSweep = 175;
    g_SrMenu.healCures = healed ? (cured ? 1 : 0) : 2;
    if (s->qty > 0)
        s->qty--;
    if (s->qty == 0)
        SrItems_RemoveSlot(k);
    SH_DBG("[SR] menu: heal re=0x%02X hp=%d cured=%d", heal, g_SrPlayer.hp, cured);
    return 1;
}

/* ---- USE / CHECK / COMBINE -------------------------------------------------- */

static void UseSelected(void)
{
    int     k = g_SrMenu.selected;
    SrSlot* s;
    int     cat;

    if (k < 0 || k >= g_SrInv.used)
        return;
    s = &g_SrInv.slot[k];
    if (s->shId != 0)
    {
        /* Key/puzzle items: SH's own trigger events do the work. */
        if (SrSh_ItemUse(s->shId))
        {
            SH_DBG("[SR] menu: USE sh=%d accepted by an item trigger", s->shId);
            CloseStatusNow();
        }
        else
            SrMenu_Notice(SR_GM56, NULL);
        return;
    }
    if (SrTab_IsWeapon(s->reId))
    {
        /* menu_item_toggle_equip 0x00401050 */
        g_SrInv.equipped = (int8_t)(g_SrInv.equipped == k ? -1 : k);
        return;
    }
    cat = SrTab_UseCategory(s->reId);
    if (cat == 7)
    {
        if (!HealUse(k))
            SrMenu_Notice(SR_GM62, NULL);
        return;
    }
    if (cat >= 0 && cat < 10)
        SrMenu_Notice(kUseFail[cat], NULL);
}

static void ApplyEffect(int effect, int a, int b)
{
    /* a = cursor slot (bVar3), b = first-selected slot (bVar4). */
    SrSlot* A = &g_SrInv.slot[a];
    SrSlot* B = &g_SrInv.slot[b];

    switch (effect)
    {
        case 1: /* menu_use_ammo_combine_a 0x00401bf0: cursor is the gun */
        case 2: /* menu_use_ammo_combine_b 0x00401c60: first item is the gun */
        {
            SrSlot* gun  = effect == 1 ? A : B;
            SrSlot* ammo = effect == 1 ? B : A;
            int     sum  = ammo->qty + (gun->qty & 0x7F);
            int     cap  = SrTab_MaxQty(gun->reId);

            if (cap < sum)
            {
                gun->qty  = (uint8_t)cap;
                ammo->qty = (uint8_t)(sum - cap);
            }
            else
            {
                gun->qty   = (uint8_t)sum;
                ammo->reId = 0;
            }
            break;
        }
        case 3: /* menu_use_qty_merge 0x00401cd0: cap 0xFA, remainder via a byte */
        {
            int sum = A->qty + B->qty;

            if (sum > SR_STACK_MAX)
            {
                A->qty = SR_STACK_MAX;
                B->qty = (uint8_t)((uint8_t)sum + 6);
            }
            else
            {
                A->qty  = (uint8_t)sum;
                B->reId = 0;
            }
            break;
        }
        case 6: /* menu_use_ammo_transfer_a 0x00401d50 */
        case 7: /* menu_use_ammo_transfer_b 0x00401da0 */
        {
            SrSlot* dst  = effect == 6 ? A : B;
            SrSlot* src  = effect == 6 ? B : A;
            int     have = src->qty;
            int     cap  = SrTab_MaxQty(dst->reId);

            if (cap < have)
            {
                dst->qty = (uint8_t)cap;
                src->qty = (uint8_t)(have - cap);
            }
            else
            {
                dst->qty  = (uint8_t)have;
                src->reId = 0;
            }
            break;
        }
        default: /* 0 replace only; 4/5 lab chemical flags (no RE lab in SH) */
            break;
    }
}

static void CombineSelected(void)
{
    int       a, b;
    SrSlot    sa, sb;
    SrCombine rec;

    if (g_SrMenu.combineFrom < 0)
    {
        g_SrMenu.combineFrom = g_SrMenu.selected;
        return;
    }
    a                    = g_SrMenu.combineFrom; /* first selected (DAT_00ae9f25) */
    b                    = g_SrMenu.selected;    /* cursor (DAT_00ae9f23) */
    g_SrMenu.combineFrom = -1;
    if (a < 0 || b < 0 || a >= g_SrInv.used || b >= g_SrInv.used || a == b)
        return;
    sa = g_SrInv.slot[a];
    sb = g_SrInv.slot[b];

    /* Class-M proxies are cosmetic: an SH bottle must not "mix" through the
     * RE chemical table just because its icon proxy is EMPTY BOTTLE. */
    if (sa.shId == 0 && sb.shId == 0 && SrTab_Combine(sb.reId, sa.reId, &rec))
    {
        /* menu_item_check_combine 0x00401960 */
        if (rec.effect > 5)
        {
            if (rec.effect == 6 ? sb.qty != 0 : sa.qty != 0)
                goto no_recipe;
        }
        if (sb.reId >= 0x13 && sb.reId <= 0x1A)
        {
            /* Chemical mixing needs RE's lab room, which SH does not have. */
            SrMenu_Notice(SR_GM50, NULL);
            return;
        }
        if (SrTab_IsHerb(sb.reId))
        {
            g_SrMenu.promptA = (int8_t)b;
            g_SrMenu.promptB = (int8_t)a;
            SrMenu_Prompt(SR_PROMPT_MIX, SR_GM53, NULL);
            return;
        }
        g_SrInv.slot[b].reId = rec.newA;
        g_SrInv.slot[a].reId = rec.newB;
        if (rec.effect != 0)
            ApplyEffect(rec.effect & 7, b, a);
        if (rec.effect == 1 || rec.effect == 2)
        {
            int gun = rec.effect == 1 ? b : a;
            SrMenu_Notice(SR_GM48, SrItems_SlotName(&g_SrInv.slot[gun]));
        }
        Compact();
        return;
    }
no_recipe:
    if (SrTab_IsHerb(sa.reId) && SrTab_IsHerb(sb.reId) && sa.shId == 0 && sb.shId == 0)
    {
        SrMenu_Notice(SR_GM54, NULL);
        return;
    }
    g_SrMenu.promptA = (int8_t)a;
    g_SrMenu.promptB = (int8_t)b;
    SrMenu_Prompt(SR_PROMPT_MOVE, SR_MOVE, NULL);
}

static void StatusAction(void)
{
    g_SrMenu.actionClosing = 1;
    g_SrMenu.actionDelay   = 8;
    if (g_SrMenu.selected < 0)
        return;
    switch (g_SrMenu.actionOption)
    {
        case 0:
            UseSelected();
            break;
        case 1:
            if (g_SrMenu.selected < g_SrInv.used)
            {
                g_SrMenu.actionMenu = 0;
                StartItemView(g_SrInv.slot[g_SrMenu.selected], 1);
            }
            break;
        default:
            CombineSelected();
            break;
    }
}

static void CloseBox(void)
{
    g_SrMenu.boxOpen  = 0;
    g_SrMenu.boxState = 0;
    SyncAfterMenu();
}

void SrItems_ToggleStatus(void)
{
    if (g_SrMenu.promptKind != SR_PROMPT_NONE || g_SrMenu.viewerMode != 0 || g_SrMenu.saveState != 0)
        return;
    if (!g_SrMenu.statusOpen && !g_SrMenu.boxOpen && SrCtl_IsAiming())
        return;
    SrAudio_Play(g_SrMenu.statusOpen ? SR_SFX_CANCEL : SR_SFX_DECIDE);
    if (g_SrMenu.boxOpen)
    {
        CloseBox();
        return;
    }
    if (g_SrMenu.statusOpen)
    {
        g_SrMenu.fade        = 0;
        g_SrMenu.fadeMode    = 2;
        g_SrMenu.menuClosing = 1;
        return;
    }
    SrItems_Reconcile();
    g_SrMenu.statusOpen    = 1;
    g_SrMenu.combineFrom   = -1;
    g_SrMenu.actionMenu    = 0;
    g_SrMenu.actionClosing = 0;
    g_SrMenu.selected      = 0;
    g_SrMenu.cursorBlink   = 0;
    g_SrMenu.ecgSweep      = 132;
    g_SrMenu.ecgSecondary  = 132;
    g_SrMenu.fade          = 0x7FFF;
    g_SrMenu.fadeMode      = 1;
}

void SrMenu_OpenBox(void)
{
    /* open_itembox 0x0041b990 (the lid animation is not ported upstream either). */
    SrAudio_Play(SR_SFX_BOX_OPEN);
    SrItems_Reconcile();
    g_SrMenu.boxOpen        = 1;
    g_SrMenu.boxState       = 1;
    g_SrMenu.boxSelected    = 0;
    g_SrMenu.selected       = 0;
    g_SrMenu.boxSlide       = 0;
    g_SrMenu.boxDir         = 0;
    g_SrMenu.repeatTimer    = 15;
    g_SrMenu.repeatMask     = 0;
    g_SrMenu.continueScroll = 0;
    g_SrMenu.combineFrom    = -1;
    g_SrMenu.actionMenu     = 0;
    g_SrMenu.ecgSweep       = 132;
    g_SrMenu.ecgSecondary   = 132;
}

static void CancelStatus(void)
{
    if (g_SrMenu.actionMenu)
    {
        g_SrMenu.actionClosing = 1;
        g_SrMenu.actionDelay   = 8;
        return;
    }
    if (g_SrMenu.combineFrom >= 0)
    {
        g_SrMenu.combineFrom = -1;
        return;
    }
    SrItems_ToggleStatus();
}

/* ---- per-tick steps ---------------------------------------------------------- */

static void MenuVisualStep(void)
{
    if (g_SrMenu.fadeMode == 1)
    {
        g_SrMenu.fade -= 0x1800;
        if (g_SrMenu.fade < 0)
        {
            g_SrMenu.fade     = 0;
            g_SrMenu.fadeMode = 0;
        }
    }
    else if (g_SrMenu.fadeMode == 2)
    {
        g_SrMenu.fade += 0xC00;
        if (g_SrMenu.fade >= 0x8000)
        {
            g_SrMenu.fade       = 0x7FFF;
            g_SrMenu.fadeMode   = 3;
            g_SrMenu.statusOpen = 0;
            g_SrMenu.boxOpen    = 0;
            SyncAfterMenu();
        }
    }
    else if (g_SrMenu.fadeMode == 3)
    {
        g_SrMenu.fade -= 0x1800;
        if (g_SrMenu.fade < 0)
        {
            g_SrMenu.fade        = 0;
            g_SrMenu.fadeMode    = 0;
            g_SrMenu.menuClosing = 0;
        }
    }
    g_SrMenu.cursorBlink--;
    if (g_SrMenu.healSweep > 0)
    {
        g_SrMenu.healSweep -= 2;
        if (g_SrMenu.healSweep < 84)
        {
            g_SrMenu.healSweep    = 0;
            g_SrMenu.ecgSweep     = 132;
            g_SrMenu.ecgSecondary = 132;
        }
        return;
    }
    g_SrMenu.ecgSweep++;
    if (g_SrMenu.ecgSweep > 131 || g_SrMenu.ecgSweep < 53)
    {
        int variant = rand() & 3;

        g_SrMenu.ecgSweep = 53;
        if (variant == (g_SrMenu.ecgWave & 3))
            variant = (variant + 1) & 3;
        g_SrMenu.ecgWave = (uint8_t)(SrCtl_HealthStatus() * 4 + variant);
    }
    g_SrMenu.ecgSecondary++;
    if (g_SrMenu.ecgSecondary > 131 || g_SrMenu.ecgSecondary < 22)
    {
        g_SrMenu.ecgSecondary = (int16_t)(g_SrMenu.ecgSweep - 31);
        g_SrMenu.ecgOldWave   = g_SrMenu.ecgWave;
    }
}

static void ConfirmPrompt(int yes)
{
    int kind = g_SrMenu.promptKind;

    SrAudio_Play(SR_SFX_DECIDE);
    if (g_SrMenu.viewerMode != 0)
        g_SrMenu.viewerExit = 1;
    g_SrMenu.promptKind      = SR_PROMPT_NONE;
    g_SrPromptResult.kind    = (uint8_t)kind;
    g_SrPromptResult.yes     = (uint8_t)(yes != 0);
    g_SrPromptResult.serial++;

    switch (kind)
    {
        case SR_PROMPT_MIX:
            if (yes)
            {
                int       a = g_SrMenu.promptA, b = g_SrMenu.promptB;
                SrCombine rec;

                if (a >= 0 && b >= 0 && a < g_SrInv.used && b < g_SrInv.used &&
                    SrTab_Combine(g_SrInv.slot[a].reId, g_SrInv.slot[b].reId, &rec))
                {
                    g_SrInv.slot[a].reId = rec.newA;
                    g_SrInv.slot[a].qty  = 1;
                    g_SrInv.slot[b].reId = rec.newB;
                    if (rec.newB == 0)
                        SrItems_RemoveSlot(b);
                    SH_DBG("[SR] menu: mixed -> 0x%02X", rec.newA);
                }
            }
            break;
        case SR_PROMPT_MOVE:
            if (yes)
                SrInv_SwapSlots(g_SrMenu.promptA, g_SrMenu.promptB);
            break;
        case SR_PROMPT_KEYUSED:
            /* RE follows gm03 with the gm07 discard question, but SH's script
             * has already consumed the key (H15 dropped the slot), so there
             * is nothing left to discard. */
            break;
        case SR_PROMPT_DISCARD:
            if (yes && g_SrMenu.promptA >= 0 && g_SrMenu.promptA < g_SrInv.used)
                SrItems_RemoveSlot(g_SrMenu.promptA);
            break;
        default: /* TAKE / NOTICE / RIBBON / NORIBBON / STATION: hosts read g_SrPromptResult */
            break;
    }
    StartNextNotice();
}

static void PromptStep(void)
{
    int r = SrUi_MsgStep();

    if (r == SR_MSG_BUSY)
        return;
    if (r == SR_MSG_IDLE)
    {
        /* No message behind the prompt (engine reset under us): answer No
         * rather than freeze the world forever. */
        if (SrUi_MsgActive())
            return;
        SH_DBG("[SR] menu: prompt %d lost its message, treated as No", g_SrMenu.promptKind);
    }
    ConfirmPrompt(r == SR_MSG_YES);
}

static void ItemViewStep(void)
{
    int mode = g_SrMenu.viewerMode;
    int inc  = mode == 2 ? 2 : 1;

    if (g_SrMenu.viewerExit)
    {
        if (g_SrMenu.viewerStep > 0)
        {
            g_SrMenu.viewerStep = (uint8_t)(g_SrMenu.viewerStep > inc ? g_SrMenu.viewerStep - inc : 0);
            return;
        }
        g_SrMenu.viewerMode = 0;
        g_SrMenu.viewerExit = 0;
        s_viewDesc          = 0;
        s_viewMsgStarted    = 0;
        if (mode == 1)
        {
            /* Cancel from CHECK reopens the action window on CHECK, no delay. */
            g_SrMenu.actionMenu    = 1;
            g_SrMenu.actionOption  = 1;
            g_SrMenu.actionDelay   = 0;
            g_SrMenu.actionClosing = 0;
        }
        else if (!g_SrMenu.statusOpen && !g_SrMenu.boxOpen)
            SyncAfterMenu();
        StartNextNotice();
        return;
    }
    if (g_SrMenu.viewerStep < 64)
    {
        g_SrMenu.viewerStep = (uint8_t)(g_SrMenu.viewerStep + inc > 64 ? 64 : g_SrMenu.viewerStep + inc);
        if (g_SrMenu.viewerStep < 64 || mode != 2)
            return;
    }
    if (mode == 2)
    {
        if (!s_viewMsgStarted)
        {
            s_viewMsgStarted = 1;
            if (g_SrMenu.promptKind == SR_PROMPT_TAKE)
                StartMsg(SR_GM00, SrItems_SlotName(&g_SrMenu.viewerSlot), 1);
            else
                StartMsg(SR_GM02, NULL, 0);
        }
        PromptStep();
        return;
    }
    if (s_viewDesc)
    {
        int r = SrUi_MsgStep();
        if (r != SR_MSG_BUSY && (r != SR_MSG_IDLE || !SrUi_MsgActive()))
            s_viewDesc = 0;
        return;
    }
    if (g_SrPad.pressed & SR_PAD_CANCEL)
    {
        SrAudio_Play(SR_SFX_CANCEL);
        g_SrMenu.viewerExit = 1;
        return;
    }
    if (g_SrPad.pressed & SR_PAD_DECIDE)
    {
        int flag = g_SrMenu.viewerSlot.shId ? -1 : SrTab_ExamineFlag(g_SrMenu.viewerSlot.reId);

        SrAudio_Play(SR_SFX_DECIDE);
        s_viewDesc = 1;
        if (flag >= 0)
            g_SrInv.examined |= 1u << flag;
        StartMsg(SrItems_SlotDesc(&g_SrMenu.viewerSlot), SrItems_SlotName(&g_SrMenu.viewerSlot), 0);
    }
}

static int TransferBox(int carried, int stored)
{
    SrSlot out, in;

    if (carried < 0 || carried >= SR_INV_SLOTS || stored < 0 || stored >= SR_BOX_SLOTS)
        return 0;
    if (carried >= g_SrInv.used && g_SrInv.box[stored].reId == 0)
        return 0;
    /* Whole records are exchanged, never merged or split; an equipped weapon
     * leaving the hand is unequipped. */
    if (g_SrInv.equipped == carried)
        g_SrInv.equipped = -1;
    memset(&out, 0, sizeof(out));
    if (carried < g_SrInv.used)
        out = g_SrInv.slot[carried];
    in                    = g_SrInv.box[stored];
    g_SrInv.box[stored]   = out;
    if (carried < g_SrInv.used)
    {
        g_SrInv.slot[carried] = in;
        if (in.reId == 0)
            SrItems_RemoveSlot(carried);
    }
    else if (in.reId != 0)
    {
        g_SrInv.slot[g_SrInv.used++] = in;
    }
    /* A boxed SH key must not satisfy SH has-item probes; a retrieved one must. */
    if (out.reId != 0 && out.shId != 0)
        SrSh_RemoveMirror(out.shId);
    if (in.reId != 0 && in.shId != 0)
        SrSh_AppendMirror(in.shId);
    return 1;
}

static void AdvanceBoxSlide(void)
{
    uint16_t raw = g_SrPad.raw;

    if (!(g_SrMenu.repeatMask & (raw >> 8)))
    {
        g_SrMenu.repeatTimer = 15;
        g_SrMenu.repeatMask  = (raw & SR_RAW_UP) ? 0x10 : (raw & SR_RAW_DOWN) ? 0x40 : 0;
    }
    else if (g_SrMenu.repeatTimer > 0)
        g_SrMenu.repeatTimer--;
    g_SrMenu.boxSlide = (int8_t)(g_SrMenu.boxSlide + g_SrMenu.boxDir);
    if (g_SrMenu.boxSlide == 15)
        g_SrMenu.boxSlide = 0;
    if (g_SrMenu.boxSlide == 0)
    {
        g_SrMenu.boxState = 2;
        if (g_SrMenu.boxDir > 0)
            g_SrMenu.boxSelected = (uint8_t)((g_SrMenu.boxSelected + 1) % SR_BOX_SLOTS);
        g_SrMenu.boxDir = 0;
    }
}

static void BoxStep(void)
{
    uint16_t raw = g_SrPad.raw, edge = g_SrPad.rawEdge, pressed = g_SrPad.pressed;

    if (g_SrMenu.boxState < 3 && (pressed & SR_PAD_CANCEL))
    {
        if (g_SrMenu.boxState == 2)
            g_SrMenu.boxState = 1;
        else
            CloseBox();
        return;
    }
    if (g_SrMenu.boxState == 1)
    {
        if (pressed & SR_PAD_DECIDE)
        {
            if (g_SrMenu.selected < 0)
            {
                CloseBox();
                return;
            }
            g_SrMenu.boxState       = 2;
            g_SrMenu.repeatTimer    = 15;
            g_SrMenu.repeatMask     = 0;
            g_SrMenu.continueScroll = 0;
        }
        else
        {
            int c = g_SrMenu.selected * 2 + 8;

            if ((edge & (SR_RAW_LEFT | SR_RAW_RIGHT)) && (c & 248) != 0)
                c ^= 2;
            if (edge & SR_RAW_UP)
            {
                c -= 4;
                if ((c & 252) == 0)
                    c = (c & 2) | 20;
            }
            else if (edge & SR_RAW_DOWN)
            {
                c += 4;
                if (c > 22)
                    c = (c & 2) | 4;
            }
            g_SrMenu.selected = (int8_t)((c - 8) / 2);
        }
        return;
    }
    if (g_SrMenu.boxState == 2)
    {
        if (pressed & SR_PAD_DECIDE)
        {
            if (TransferBox(g_SrMenu.selected, g_SrMenu.boxSelected))
                g_SrMenu.boxState = 1;
            return;
        }
        if (!(edge & (SR_RAW_UP | SR_RAW_DOWN)) && !g_SrMenu.continueScroll)
            return;
        if (!(raw & (SR_RAW_UP | SR_RAW_DOWN)))
        {
            g_SrMenu.repeatTimer = 15;
            g_SrMenu.repeatMask  = 0;
            return;
        }
        SrAudio_Play(SR_SFX_BOX_SCROLL);
        g_SrMenu.boxState       = 3;
        g_SrMenu.continueScroll = 1;
        if (raw & SR_RAW_UP)
        {
            g_SrMenu.boxSlide    = 15;
            g_SrMenu.boxDir      = -1;
            g_SrMenu.boxSelected = (uint8_t)((g_SrMenu.boxSelected + SR_BOX_SLOTS - 1) % SR_BOX_SLOTS);
        }
        else
        {
            g_SrMenu.boxSlide = 0;
            g_SrMenu.boxDir   = 1;
        }
        if ((g_SrMenu.repeatMask & (raw >> 8)) && g_SrMenu.repeatTimer == 0)
            g_SrMenu.boxDir = (int8_t)(g_SrMenu.boxDir * 3);
        AdvanceBoxSlide();
        return;
    }
    AdvanceBoxSlide();
}

static void StatusStep(void)
{
    uint16_t edge = g_SrPad.rawEdge, pressed = g_SrPad.pressed;
    int      c;

    if (pressed & SR_PAD_CANCEL)
    {
        CancelStatus();
        return;
    }
    if (g_SrMenu.actionMenu)
    {
        if (g_SrMenu.actionClosing)
        {
            if (g_SrMenu.actionDelay > 0)
                g_SrMenu.actionDelay--;
            if (g_SrMenu.actionDelay == 0)
            {
                g_SrMenu.actionMenu    = 0;
                g_SrMenu.actionClosing = 0;
            }
            return;
        }
        if (g_SrMenu.actionDelay > 0)
        {
            g_SrMenu.actionDelay--;
            return;
        }
        if ((pressed & SR_PAD_FWD) && g_SrMenu.actionOption > 0)
            g_SrMenu.actionOption--;
        if ((pressed & SR_PAD_BACK) && g_SrMenu.actionOption < 2)
            g_SrMenu.actionOption++;
        if (pressed & SR_PAD_DECIDE)
            StatusAction();
        return;
    }
    c = g_SrMenu.selected * 2 + 8;
    if (edge & (SR_RAW_LEFT | SR_RAW_RIGHT))
        c ^= 2;
    if (edge & SR_RAW_UP)
    {
        if ((c & 252) == 0)
            c += 20;
        else
            c -= 4;
    }
    else if (edge & SR_RAW_DOWN)
    {
        c += 4;
        if (c > 22)
            c &= 2;
    }
    g_SrMenu.selected = (int8_t)((c - 8) / 2);
    if (edge & SR_RAW_DIRS)
        g_SrMenu.cursorBlink = 0;
    if (!(pressed & SR_PAD_DECIDE))
        return;
    switch (g_SrMenu.selected)
    {
        case -1: /* EXIT */
            SrItems_ToggleStatus();
            return;
        case -4: /* MAP: hand over to SH's own map screen */
            if (SrSh_CanOpenMap())
            {
                CloseStatusNow();
                SrSh_OpenMap();
            }
            return;
        case -3: /* FILE */
        case -2: /* RADIO */
            return;
        default:
            break;
    }
    if (g_SrMenu.combineFrom >= 0)
        CombineSelected();
    else if (g_SrMenu.selected < g_SrInv.used)
    {
        g_SrMenu.actionMenu    = 1;
        g_SrMenu.actionOption  = 0;
        g_SrMenu.actionDelay   = 8;
        g_SrMenu.actionClosing = 0;
    }
}

void SrItems_MenuTick(void)
{
    uint16_t pressed = g_SrPad.pressed;

    /* recon_re1_gameplay 1, step 3: menu click sounds. */
    if ((g_SrMenu.statusOpen || g_SrMenu.boxOpen) && g_SrMenu.promptKind == SR_PROMPT_NONE &&
        g_SrMenu.viewerMode == 0 && g_SrMenu.fadeMode == 0)
    {
        if (g_SrPad.rawEdge & SR_RAW_DIRS)
            SrAudio_Play(SR_SFX_CURSOR);
        if (pressed & SR_PAD_DECIDE)
            SrAudio_Play(SR_SFX_DECIDE);
        else if (pressed & SR_PAD_CANCEL)
            SrAudio_Play(SR_SFX_CANCEL);
    }
    /* Step 4: the status button closes what it opened (ignored mid-fade,
     * in the viewer and under a prompt). */
    if ((pressed & SR_PAD_STATUS) && (g_SrMenu.statusOpen || g_SrMenu.boxOpen) &&
        g_SrMenu.promptKind == SR_PROMPT_NONE && g_SrMenu.viewerMode == 0 && g_SrMenu.fadeMode == 0 &&
        g_SrMenu.saveState == 0)
    {
        SrItems_ToggleStatus();
        return;
    }
    /* Step 5. */
    if (g_SrMenu.statusOpen || g_SrMenu.boxOpen || g_SrMenu.promptKind != SR_PROMPT_NONE || g_SrMenu.fadeMode != 0)
    {
        MenuVisualStep();
        if (g_SrMenu.fadeMode != 0)
            return;
    }
    /* Step 6: priority dispatch (the typewriter screen is M4; saveState stays 0). */
    if (g_SrMenu.viewerMode != 0)
        ItemViewStep();
    else if (g_SrMenu.promptKind != SR_PROMPT_NONE)
        PromptStep();
    else if (g_SrMenu.boxOpen)
        BoxStep();
    else if (g_SrMenu.statusOpen)
        StatusStep();
    StartNextNotice();
}
