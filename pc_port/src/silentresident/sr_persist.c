/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident: persistence of the RE state (inventory, box, examine bits,
 * ribbon locations, RE HP) that s_Savegame has no room for.
 *
 * s_Savegame is a fixed 636-byte record written verbatim to the emulated
 * memcard, so the RE state lives in a sidecar file next to the .MCD images
 * (sr_state.bin in the working directory). Records are keyed by the caller's
 * slot key ("mc<dev>_<file>_<elem>", "qs<n>", "autosave") and guarded by a
 * fingerprint of the SH savegame they belong to, so a vanilla save or an SR
 * record from an older save in the same slot is never paired with the wrong
 * game: those fall back to Sr_DeriveFromSh.
 *
 * Byte layout is explicit little-endian so the file is the same on every
 * build; nothing read from it is ever used as a pointer or an unchecked index.
 *
 * The memcard save itself also carries an SH-readable copy of the RE items
 * (Sr_SaveWriteBack, design R9) so that silentresident=0, or a lost sidecar,
 * still finds Harry's guns, ammo and healing items. */

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/item_screens.h"
#include "bodyprog/items.h"
#include "bodyprog/math/fixed_point.h"
#include "bodyprog/savegame.h"
#include "sh_log.h"

#include <stdio.h>
#include <string.h>

#include "sr.h"
#include "sr_items_internal.h"

#define SR_SIDECAR      "sr_state.bin"
#define SR_SIDECAR_TMP  "sr_state.bin.tmp"
#define SR_MAGIC        "SRS1"
#define SR_VERSION      1u
#define SR_MAX_RECORDS  64
#define SR_KEY_LEN      24
#define SR_HDR_SIZE     16
#define SR_INV_BYTES    (SR_INV_SLOTS * 4 + 2 + SR_BOX_SLOTS * 4 + 4 + 4 + 2)
#define SR_REC_SIZE     288

typedef char SrRecFits[(SR_KEY_LEN + 8 + SR_INV_BYTES + 3 <= SR_REC_SIZE) ? 1 : -1];

typedef struct
{
    int         valid;
    SrInventory inv;
    int16_t     hp;
    uint8_t     poison;
} SrTwin;

static SrTwin s_twin;

/* ---- little-endian helpers ---------------------------------------------- */

static void wr16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t* p, uint32_t v) { wr16(p, v); wr16(p + 2, v >> 16); }
static uint32_t rd16(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t* p) { return rd16(p) | (rd16(p + 2) << 16); }

static void PutSlot(uint8_t* p, const SrSlot* s)
{
    p[0] = s->reId;
    p[1] = s->qty;
    p[2] = s->shId;
    p[3] = s->flags;
}

static void GetSlot(const uint8_t* p, SrSlot* s)
{
    const SrMapEntry* e;

    s->reId  = p[0] < SR_RE_ITEM_COUNT ? p[0] : 0;
    s->qty   = p[1];
    s->shId  = p[2];
    s->flags = p[3];
    /* A class-M record's shId is written straight into SH items[] when it
     * leaves the box, so it must be a mirrored id whose proxy is this reId;
     * anything else is a damaged record and the whole slot goes. */
    if (s->shId != 0)
    {
        e = SrMap_Find(s->shId);
        if (!e || e->cls != SR_CLS_M || e->reId != s->reId)
            s->reId = 0;
    }
    if (s->reId == 0)
        memset(s, 0, sizeof(*s));
}

static void PackInv(uint8_t* p, const SrInventory* inv)
{
    int i;

    for (i = 0; i < SR_INV_SLOTS; i++, p += 4)
        PutSlot(p, &inv->slot[i]);
    p[0] = inv->used;
    p[1] = (uint8_t)inv->equipped;
    p += 2;
    for (i = 0; i < SR_BOX_SLOTS; i++, p += 4)
        PutSlot(p, &inv->box[i]);
    wr32(p, inv->examined);
    wr32(p + 4, inv->ribbonLocBits);
    wr16(p + 8, inv->saveCounter);
}

static void UnpackInv(const uint8_t* p, SrInventory* inv)
{
    int i, n = 0;

    memset(inv, 0, sizeof(*inv));
    for (i = 0; i < SR_INV_SLOTS; i++, p += 4)
        GetSlot(p, &inv->slot[i]);
    /* Re-derive 'used' from the packed slots instead of trusting the byte. */
    while (n < SR_INV_SLOTS && inv->slot[n].reId != 0)
        n++;
    for (i = n; i < SR_INV_SLOTS; i++)
        memset(&inv->slot[i], 0, sizeof(SrSlot));
    inv->used     = (uint8_t)n;
    inv->equipped = (int8_t)p[1];
    if (inv->equipped < -1 || inv->equipped >= n)
        inv->equipped = -1;
    p += 2;
    for (i = 0; i < SR_BOX_SLOTS; i++, p += 4)
        GetSlot(p, &inv->box[i]);
    inv->examined      = rd32(p);
    inv->ribbonLocBits = rd32(p + 4);
    inv->saveCounter   = (uint16_t)rd16(p + 8);
}

static uint32_t Fingerprint(void)
{
    const s_Savegame* sg = g_SavegamePtr;
    uint8_t           b[20];
    uint32_t          h = 2166136261u;
    int               i;

    wr16(b, (uint16_t)sg->savegameCount);
    wr32(b + 2, (uint32_t)sg->gameplayTimer);
    b[6] = (uint8_t)sg->mapIdx;
    b[7] = (uint8_t)sg->mapRoomIdx;
    b[8] = (uint8_t)sg->locationId;
    wr32(b + 9, (uint32_t)sg->playerHealth);
    wr32(b + 13, (uint32_t)sg->playerPositionX);
    for (i = 0; i < 17; i++)
    {
        h ^= b[i];
        h *= 16777619u;
    }
    return h;
}

/* ---- sidecar file ----------------------------------------------------------- */

typedef struct
{
    uint32_t count, stamp;
    uint8_t  rec[SR_MAX_RECORDS][SR_REC_SIZE];
} SrSidecar;

static SrSidecar s_file; /* 18 KB: static so it never lands on the stack */

static void FileLoad(void)
{
    FILE*   f;
    uint8_t hdr[SR_HDR_SIZE];
    size_t  i;

    memset(&s_file, 0, sizeof(s_file));
    f = fopen(SR_SIDECAR, "rb");
    if (!f)
        return;
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, SR_MAGIC, 4) != 0 || rd32(hdr + 4) != SR_VERSION)
    {
        SH_DBG("[SR] persist: %s has a foreign header, ignored", SR_SIDECAR);
        fclose(f);
        return;
    }
    s_file.count = rd32(hdr + 8);
    s_file.stamp = rd32(hdr + 12);
    if (s_file.count > SR_MAX_RECORDS)
        s_file.count = SR_MAX_RECORDS;
    for (i = 0; i < s_file.count; i++)
    {
        if (fread(s_file.rec[i], 1, SR_REC_SIZE, f) != SR_REC_SIZE)
        {
            s_file.count = (uint32_t)i;
            break;
        }
    }
    fclose(f);
}

static int FileStore(void)
{
    FILE*   f;
    uint8_t hdr[SR_HDR_SIZE];
    size_t  i;
    int     ok = 1;

    memcpy(hdr, SR_MAGIC, 4);
    wr32(hdr + 4, SR_VERSION);
    wr32(hdr + 8, s_file.count);
    wr32(hdr + 12, s_file.stamp);
    /* Write a temp file and swap it in, so a crash mid-write never leaves a
     * truncated sidecar behind. */
    f = fopen(SR_SIDECAR_TMP, "wb");
    if (!f)
    {
        SH_DBG("[SR] persist: cannot write %s", SR_SIDECAR_TMP);
        return 0;
    }
    if (fwrite(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
        ok = 0;
    for (i = 0; ok && i < s_file.count; i++)
    {
        if (fwrite(s_file.rec[i], 1, SR_REC_SIZE, f) != SR_REC_SIZE)
            ok = 0;
    }
    if (fclose(f) != 0)
        ok = 0;
    if (!ok)
    {
        remove(SR_SIDECAR_TMP);
        SH_DBG("[SR] persist: short write, sidecar left unchanged");
        return 0;
    }
    /* rename() will not replace an existing file on Windows. */
    if (rename(SR_SIDECAR_TMP, SR_SIDECAR) != 0)
    {
        remove(SR_SIDECAR);
        if (rename(SR_SIDECAR_TMP, SR_SIDECAR) != 0)
        {
            SH_DBG("[SR] persist: cannot replace %s", SR_SIDECAR);
            return 0;
        }
    }
    return 1;
}

static int FindRecord(const char* key)
{
    uint32_t i;

    for (i = 0; i < s_file.count; i++)
    {
        if (strncmp((const char*)s_file.rec[i], key, SR_KEY_LEN) == 0)
            return (int)i;
    }
    return -1;
}

static void WriteRecord(const char* key, uint32_t fp, const SrInventory* inv, int hp, int poison)
{
    int      k;
    uint8_t* r;

    FileLoad();
    k = FindRecord(key);
    if (k < 0)
    {
        if (s_file.count < SR_MAX_RECORDS)
            k = (int)s_file.count++;
        else
        {
            uint32_t i, oldest = 0;

            /* Least recently written record makes room. */
            for (i = 1; i < s_file.count; i++)
            {
                if (rd32(s_file.rec[i] + SR_KEY_LEN + 4) < rd32(s_file.rec[oldest] + SR_KEY_LEN + 4))
                    oldest = i;
            }
            k = (int)oldest;
        }
    }
    r = s_file.rec[k];
    memset(r, 0, SR_REC_SIZE);
    strncpy((char*)r, key, SR_KEY_LEN - 1);
    wr32(r + SR_KEY_LEN, fp);
    wr32(r + SR_KEY_LEN + 4, ++s_file.stamp);
    PackInv(r + SR_KEY_LEN + 8, inv);
    wr16(r + SR_KEY_LEN + 8 + SR_INV_BYTES, (uint16_t)(int16_t)hp);
    r[SR_KEY_LEN + 8 + SR_INV_BYTES + 2] = (uint8_t)poison;
    if (FileStore())
        SH_DBG("[SR] persist: saved '%s' fp=%08X used=%d hp=%d", key, fp, inv->used, hp);
}

static int ReadRecord(const char* key, uint32_t fp, SrInventory* inv, int* hp, int* poison)
{
    int            k;
    const uint8_t* r;

    FileLoad();
    k = FindRecord(key);
    if (k < 0)
        return 0;
    r = s_file.rec[k];
    if (rd32(r + SR_KEY_LEN) != fp)
    {
        SH_DBG("[SR] persist: '%s' fingerprint %08X != save %08X (other save in this slot)", key,
               rd32(r + SR_KEY_LEN), fp);
        return 0;
    }
    UnpackInv(r + SR_KEY_LEN + 8, inv);
    *hp     = (int16_t)rd16(r + SR_KEY_LEN + 8 + SR_INV_BYTES);
    *poison = r[SR_KEY_LEN + 8 + SR_INV_BYTES + 2];
    return 1;
}

/* ---- SH items[] cleanup ---------------------------------------------------------- */

/* Class-C items are RE-only; any left in SH items[] would be counted twice. */
static void StripClassC(void)
{
    int i, n = g_SavegamePtr->inventorySlotCount, changed = 0;

    if (n > INV_ITEM_COUNT_MAX)
        n = INV_ITEM_COUNT_MAX;
    for (i = 0; i < n; i++)
    {
        u8 id = g_SavegamePtr->items[i].id_0;
        if (id != (u8)InvItemId_Empty && SrMap_Class(id) == SR_CLS_C)
        {
            g_SavegamePtr->items[i].id_0    = (u8)InvItemId_Empty;
            g_SavegamePtr->items[i].count_1 = 0;
            changed                         = 1;
        }
    }
    if (SrMap_Class(g_SavegamePtr->equippedWeapon) == SR_CLS_C)
        g_SavegamePtr->equippedWeapon = InvItemId_Unequipped;
    if (changed)
        g_SavegamePtr->inventorySlotCount = func_8004F190(g_SavegamePtr);
}

static void ApplyLive(const SrInventory* inv, int hp, int poison)
{
    int i;

    g_SrInv = *inv;
    SrMenu_ResetAll();
    StripClassC();
    /* The R9 write-back put boxed class-M items into the saved items[] so a
     * vanilla load can still use them; under SR the box record wins, or
     * Reconcile would read them as carried and pull them out of the box. */
    for (i = 0; i < SR_BOX_SLOTS; i++)
    {
        if (g_SrInv.box[i].shId != 0)
            SrSh_RemoveMirror(g_SrInv.box[i].shId);
    }
    SrItems_Reconcile();
    g_SrPlayer.poison = (uint8_t)poison;
    /* hp <= 0 is a save written mid-death (or a damaged record): reviving at
     * full health would turn the save into a way out of dying. */
    SrCtl_SetHp(hp > 0 ? hp : 1);
    SrCtl_SyncWeaponModel();
}

/* ---- R9: SH-readable copy of the RE inventory at save time ------------------- */

static struct
{
    int             armed;
    s_InventoryItem items[INV_ITEM_COUNT_MAX];
    u8              slotCount;
    u8              equipped;
} s_wb;

static int WbFind(u8 shId)
{
    int i;

    for (i = 0; i < INV_ITEM_COUNT_MAX; i++)
    {
        if (g_SavegamePtr->items[i].id_0 == shId)
            return i;
    }
    return -1;
}

static int WbFree(void)
{
    return WbFind((u8)InvItemId_Empty);
}

/* Appends or merges one RE record as its SH item. Weapons and the knife are
 * single items in SH, so a second copy is not added. */
static u8 WbPut(const SrSlot* s)
{
    const SrMapEntry* e;
    int               k, count;

    if (s->reId == 0)
        return 0;
    if (s->shId != 0)
    {
        /* Carried mirrors are already in items[]; boxed ones are not. */
        if (!SrSh_Has(s->shId) && (k = WbFree()) >= 0)
        {
            g_SavegamePtr->items[k].id_0    = s->shId;
            g_SavegamePtr->items[k].count_1 = 1;
        }
        return s->shId;
    }
    e = SrMap_FindRe(s->reId);
    if (!e)
        return 0;
    count = e->qtyRule == SR_QTY_MAX ? 1 : s->qty;
    if (count <= 0 && !SrTab_IsWeapon(s->reId))
        return 0;
    k = WbFind(e->shId);
    if (k >= 0)
    {
        if (!SrTab_IsWeapon(s->reId))
        {
            count += g_SavegamePtr->items[k].count_1;
            g_SavegamePtr->items[k].count_1 = (u8)(count > 255 ? 255 : count);
        }
        return e->shId;
    }
    k = WbFree();
    if (k < 0)
    {
        SH_DBG("[SR] persist: SH items[] full, re=0x%02X not written back", s->reId);
        return 0;
    }
    g_SavegamePtr->items[k].id_0    = e->shId;
    g_SavegamePtr->items[k].count_1 = (u8)(count > 255 ? 255 : count);
    return e->shId;
}

void Sr_SaveWriteBack(void)
{
    int i;
    u8  eq;

    if (!Sr_Active() || s_wb.armed)
        return;
    memcpy(s_wb.items, g_SavegamePtr->items, sizeof(s_wb.items));
    s_wb.slotCount = g_SavegamePtr->inventorySlotCount;
    s_wb.equipped  = g_SavegamePtr->equippedWeapon;
    s_wb.armed     = 1;

    for (i = 0; i < g_SrInv.used && i < SR_INV_SLOTS; i++)
    {
        eq = WbPut(&g_SrInv.slot[i]);
        if (i == g_SrInv.equipped && eq != 0 && g_SrInv.slot[i].shId == 0 && SrTab_IsWeapon(g_SrInv.slot[i].reId))
            g_SavegamePtr->equippedWeapon = eq;
    }
    for (i = 0; i < SR_BOX_SLOTS; i++)
        WbPut(&g_SrInv.box[i]);
    g_SavegamePtr->inventorySlotCount = func_8004F190(g_SavegamePtr);
    SH_DBG("[SR] persist: items[] written back for the memcard save (slots %d, equipped %d)",
           g_SavegamePtr->inventorySlotCount, g_SavegamePtr->equippedWeapon);
}

void Sr_SaveWriteBackUndo(void)
{
    if (!s_wb.armed)
        return;
    memcpy(g_SavegamePtr->items, s_wb.items, sizeof(s_wb.items));
    g_SavegamePtr->inventorySlotCount = s_wb.slotCount;
    g_SavegamePtr->equippedWeapon     = s_wb.equipped;
    s_wb.armed                        = 0;
}

/* ---- public entry points -------------------------------------------------------- */

void Sr_StateSave(const char* key)
{
    if (!Sr_Active() || key == NULL || key[0] == '\0')
        return;
    WriteRecord(key, Fingerprint(), &g_SrInv, g_SrPlayer.hp, g_SrPlayer.poison);
}

int Sr_StateLoad(const char* key)
{
    SrInventory inv;
    int         hp = 0, poison = 0;

    if (!Sr_Active() || key == NULL || key[0] == '\0')
        return 0;
    if (!ReadRecord(key, Fingerprint(), &inv, &hp, &poison))
        return 0;
    ApplyLive(&inv, hp, poison);
    SH_DBG("[SR] persist: loaded '%s' used=%d hp=%d", key, g_SrInv.used, g_SrPlayer.hp);
    return 1;
}

void Sr_DeriveFromSh(void)
{
    u8  boxed[INV_ITEM_COUNT_MAX];
    int nBoxed = 0, i, n, hp;
    int equipRe = 0;

    if (!Sr_Active())
        return;
    memset(&g_SrInv, 0, sizeof(g_SrInv));
    g_SrInv.equipped = -1;
    /* A vanilla save has no ribbons; seed the configured start so the next
     * save point is not a dead end. */
    if (g_SrCfgStartRibbons > 0)
    {
        g_SrInv.slot[0].reId = SR_IT_INK_RIBBON;
        g_SrInv.slot[0].qty  = (uint8_t)(g_SrCfgStartRibbons > SR_STACK_MAX ? SR_STACK_MAX : g_SrCfgStartRibbons);
        g_SrInv.used         = 1;
    }
    {
        const SrMapEntry* eq = SrMap_Find(g_SavegamePtr->equippedWeapon);
        if (eq && eq->cls == SR_CLS_C)
            equipRe = eq->reId;
    }

    n = g_SavegamePtr->inventorySlotCount;
    if (n > INV_ITEM_COUNT_MAX)
        n = INV_ITEM_COUNT_MAX;
    for (i = 0; i < n; i++)
    {
        u8                id    = g_SavegamePtr->items[i].id_0;
        int               count = g_SavegamePtr->items[i].count_1;
        const SrMapEntry* e;
        SrSlot            s;

        if (id == (u8)InvItemId_Empty)
            continue;
        e = SrMap_Find(id);
        if (!e || e->cls == SR_CLS_NONE || e->cls == SR_CLS_S)
            continue;
        memset(&s, 0, sizeof(s));
        s.reId = e->reId;
        if (e->cls == SR_CLS_M)
        {
            if (count <= 0)
                continue;
            s.qty  = 1;
            s.shId = id;
            if (!SrInv_AddCarried(s.reId, 1, id) && SrInv_BoxPut(s))
                boxed[nBoxed++] = id;
            continue;
        }
        /* Class C, same quantity rules as the H14 conversion (no notices:
         * this is a load, not a pickup). */
        if (e->qtyRule == SR_QTY_ONE)
        {
            int k;
            s.qty = 1;
            for (k = 0; k < (count > 0 ? count : 1); k++)
                if (!SrInv_AddCarried(s.reId, 1, 0) && !SrInv_BoxPut(s))
                    break;
            continue;
        }
        if (e->qtyRule == SR_QTY_MAX || SrTab_IsWeapon(s.reId))
        {
            int cap = SrTab_MaxQty(s.reId);
            s.qty   = (uint8_t)(e->qtyRule == SR_QTY_MAX ? cap : (count > cap ? cap : count));
            if (!SrInv_AddCarried(s.reId, s.qty, 0))
                SrInv_BoxPut(s);
            continue;
        }
        while (count > 0)
        {
            s.qty = (uint8_t)(count > SR_STACK_MAX ? SR_STACK_MAX : count);
            count -= s.qty;
            if (!SrInv_AddCarried(s.reId, s.qty, 0) && !SrInv_BoxPut(s))
                break;
        }
    }
    if (equipRe != 0)
    {
        int k = SrItems_Find(equipRe);
        if (k >= 0)
            g_SrInv.equipped = (int8_t)k;
    }
    StripClassC();
    for (i = 0; i < nBoxed; i++)
        SrSh_RemoveMirror(boxed[i]);

    hp = (int)(((int64_t)g_SavegamePtr->playerHealth * SR_MAX_HP) / Q12(100.0f));
    if (hp <= 0 || hp > SR_MAX_HP)
        hp = SR_MAX_HP;
    SrMenu_ResetAll();
    g_SrPlayer.poison = 0;
    SrCtl_SetHp(hp);
    SrCtl_SyncWeaponModel();
    SH_DBG("[SR] persist: derived RE state from SH items[] used=%d boxed=%d hp=%d", g_SrInv.used, nBoxed, hp);
}

void Sr_OnAutosave(void)
{
    if (!Sr_Active())
        return;
    s_twin.valid  = 1;
    s_twin.inv    = g_SrInv;
    s_twin.hp     = g_SrPlayer.hp;
    s_twin.poison = g_SrPlayer.poison;
    WriteRecord("autosave", Fingerprint(), &g_SrInv, g_SrPlayer.hp, g_SrPlayer.poison);
}

void Sr_OnContinue(void)
{
    SrInventory inv;
    int         hp = 0, poison = 0;

    if (!Sr_Active())
        return;
    if (s_twin.valid)
    {
        ApplyLive(&s_twin.inv, s_twin.hp, s_twin.poison);
        SH_DBG("[SR] persist: continue from in-memory twin");
        return;
    }
    /* First Continue after a boot: the twin only survives on disk. */
    if (ReadRecord("autosave", Fingerprint(), &inv, &hp, &poison))
    {
        ApplyLive(&inv, hp, poison);
        SH_DBG("[SR] persist: continue from sidecar autosave");
        return;
    }
    Sr_DeriveFromSh();
}
