/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SR_ITEMS_INTERNAL_H
#define SR_ITEMS_INTERNAL_H

/* Private contract between the items module's files (sr_item_tables.c,
 * sr_items.c, sr_menu.c, sr_pickup.c, sr_station.c, sr_persist.c). Nothing
 * outside the items module includes this; the shared API is sr.h section 6.
 * Self-contained like sr.h so the table/inventory files need no SH headers. */

#include "sr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * RE item table (sr_item_tables.c), ported from the RE1 PC decomp
 * ========================================================================= */

/* SR_RE_ITEM_COUNT lives in sr.h: the console validates ids against it too. */

typedef struct
{
    const char* name;        /* g_ItemNamePointers[id-1] */
    const char* unknownName; /* g_UnknownItemNamePointers[lookup[2]] (== name when no examine flag) */
    const char* desc;        /* g_ItemDescriptions[id-1]; '\n' line break, '\f' page break */
    uint8_t     maxQty;      /* g_ItemMaxQty[id*4]: magazine size / pickup default */
    uint8_t     heal;        /* g_ItemHealTable[id]: only meaningful for 0x41..0x4B */
    uint8_t     lookup[4];   /* g_ItemImageLookupTable[id*4]: icon, combine idx, examine flag, flags */
    const char* ivm;         /* "Item_m2/I##V.IVM" via g_ItemModelFileNames[lookup[0]], or NULL */
} SrReItem;

const SrReItem* SrTab_Item(int reId);       /* NULL when out of 1..0x4D */
int  SrTab_MaxQty(int reId);
int  SrTab_Heal(int reId);                  /* 0 outside 0x41..0x4B (the table byte is unrelated data there) */
int  SrTab_ExamineFlag(int reId);           /* 0..15, or -1 */
int  SrTab_IconRow(int reId, int* outSheet);/* see SrItems_SlotIcon */
int  SrTab_UseCategory(int reId);           /* menu_item_use_item 0x00401070 dispatch index 0..9, -1 below 0x0B */

/* One combine record of g_ItemCombinePtrs[lookup[1] of the CURSOR item]. */
typedef struct
{
    uint8_t other, newA, newB, effect;
} SrCombine;

/* Recipe lookup exactly as menu_item_check_combine 0x00401960 reads it: the
 * table of cursorId, searched for a record whose 'other' is firstId. 1 = found. */
int SrTab_Combine(int cursorId, int firstId, SrCombine* out);

static inline int SrTab_IsHerb(int reId)      { return reId >= 0x43 && reId <= 0x4B; } /* (0x42 < id < 0x4c) */
static inline int SrTab_IsStackable(int reId) { return (reId >= 0x0B && reId <= 0x12) || reId == SR_IT_INK_RIBBON; }
static inline int SrTab_IsWeapon(int reId)    { return reId >= 0x01 && reId <= 0x0A; }

/* SH -> RE map (design doc section 6). */
enum
{
    SR_CLS_NONE = 0, /* never in an inventory (cutscene ids, unknown) */
    SR_CLS_C    = 1, /* converted: RE only */
    SR_CLS_M    = 2, /* mirrored: RE slot (proxy reId + shId) AND SH items[] */
    SR_CLS_S    = 3  /* system: SH toggle flags only */
};

enum
{
    SR_QTY_COUNT = 0, /* RE qty = SH count (clamped 1..250) */
    SR_QTY_ONE   = 1, /* one RE slot of qty 1 per SH unit (herbs/sprays never stack) */
    SR_QTY_MAX   = 2  /* RE maxQty (weapons SH hands out without a meaningful count) */
};

typedef struct
{
    uint8_t     shId;
    uint8_t     cls;
    uint8_t     reId;    /* RE item (class C) or icon/model proxy (class M) */
    uint8_t     qtyRule;
    const char* display; /* RE-style name; for class M this is what the status screen prints */
} SrMapEntry;

const SrMapEntry* SrMap_Find(int shId); /* NULL = unmapped (treated as class NONE) */
int  SrMap_Class(int shId);
const SrMapEntry* SrMap_FindRe(int reId); /* class-C row for an RE id, NULL = SH has no equivalent */

/* SH texts for class-M items (SH g_ItemDescriptions by id-32, PAL language
 * pack first), converted to the RE font's ASCII: '_' -> ' ', tab indents
 * dropped. Returns NULL when SH has no usable ASCII text. */
const char* SrMap_ShDesc(int shId);

/* =========================================================================
 * Inventory internals (sr_items.c)
 * ========================================================================= */

/* AddItem without the box fallback: room_event_item_pickup 0x00451700. */
int  SrInv_AddCarried(int reId, int qty, int shId);
/* Box: first free box slot or -1. */
int  SrInv_BoxFree(void);
int  SrInv_BoxPut(SrSlot s); /* 1 if stored */
/* Locate a class-M record by SH id: *where 0 carried, 1 box. -1 if absent. */
int  SrInv_FindSh(int shId, int* where);
/* Equip helpers keep g_SrInv.equipped coherent when slots move. */
void SrInv_SwapSlots(int a, int b);
int  SrInv_AnyKnife(void); /* carried or boxed COMBAT KNIFE */

/* =========================================================================
 * Menu internals (sr_menu.c)
 * ========================================================================= */

/* Notice through the message engine (promptKind NOTICE). Queued when a prompt
 * is already up so a "sent to the item box" line is never lost. itemName fills
 * "\\i". */
void SrMenu_Notice(const char* text, const char* itemName);
void SrMenu_NoticeKind(int kind, const char* text, const char* itemName); /* NOTICE or KEYUSED */
/* Starts a yes/no or chooser prompt of the given kind. */
void SrMenu_Prompt(int kind, const char* text, const char* itemName);
/* Opens the item box from the save-point station (status frame + box). */
void SrMenu_OpenBox(void);
/* Pickup viewer (mode 2) + TAKE or NOTICE prompt for the SR pickup host. */
void SrMenu_BeginPickup(SrSlot s, int canCarry);
/* Last finished prompt: kind + answer, for SR-hosted flows (pickup, station). */
typedef struct
{
    uint8_t kind;   /* SR_PROMPT_* that finished, 0 none */
    uint8_t yes;    /* 1 = Yes / first option */
    uint8_t serial; /* bumps on every finished prompt */
} SrPromptResult;
extern SrPromptResult g_SrPromptResult;
void SrMenu_ResetAll(void); /* new game / load: no menu, no prompt */

/* =========================================================================
 * SH bridge (sr_pickup.c) -- the only items code that edits SH items[]
 * ========================================================================= */

/* Remove a class-M item from SH items[] (boxing) without re-entering H15. */
void SrSh_RemoveMirror(int shId);
/* Re-append a class-M item to SH items[] (taken out of the box): raw append +
 * func_8004F190, skipping the pickup counters Inventory_AddSpecialItem bumps. */
void SrSh_AppendMirror(int shId);
/* 1 if SH items[] holds shId with count > 0. */
int  SrSh_Has(int shId);
/* Safety net: SH items[] is authoritative for class-M PRESENCE, RE for order. */
void SrItems_Reconcile(void);
/* Replicates Inventory_ItemUse 0x8004E6D4 for a class-M item. 1 = accepted
 * (lastUsedItem set, caller closes the status screen). */
int  SrSh_ItemUse(int shId);
/* MAP tab: 1 if SH can show its map now (HAS_MAP). */
int  SrSh_CanOpenMap(void);
void SrSh_OpenMap(void);

/* Text helper shared by menu/station/pickup. */
const char* SrItems_NameForId(int reId); /* unknown-name rule for a bare RE id */

#ifdef __cplusplus
}
#endif

#endif /* SR_ITEMS_INTERNAL_H */
