/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident core: config mirrors, the activity gate, the 30 Hz RE clock,
 * the per-tick dispatch (upstream MovePlayer / Duke re_move_player order,
 * recon_re1_gameplay 1), the world freeze and the "sr" console command. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "bodyprog/sys/joy.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/player.h"
#include "bodyprog/savegame.h"
#include "bodyprog/screen/screen_data.h"
#include "bodyprog/chara/chara.h"
#include "sh_log.h"

#include "sr.h"
#include "sr_control_internal.h"

int  g_SrCfgEnabled          = 1;
char g_SrCfgRe1Path[512]     = "";
int  g_SrCfgScalePct         = 100;
int  g_SrCfgFixedCam         = 0;
int  g_SrCfgTitle            = 1;
int  g_SrCfgStartRibbons     = 3;
int  g_SrCfgDebug            = 0;

int      g_SrAssetsOk = 0;
int      g_SrTicksDue = 0;
uint32_t g_SrFrame    = 0;
uint32_t g_SrGameplayFrameTag = 0;

/* RE clock: Q12 seconds * 30, so one RE tick = 4096. Carries the fraction
 * across frames so the long-run tick rate is exactly 30 Hz at any fps. */
static int32_t s_tickAcc;
static uint8_t s_menuWasOpen;
static uint8_t s_frozen;

extern int g_PsxPresentLastFrame;
extern int g_PcFreezeReleasePending;

void Sr_Init(void)
{
    int dataOk;
    int jillOk = 0;
    int audioOk;

    if (!g_SrCfgEnabled)
    {
        SH_DBG("[SR] disabled by config (silentresident=0)");
        return;
    }

    dataOk = SrData_Init() && SrData_LoadJill();
    if (dataOk)
        jillOk = SrJill_Init();
    g_SrAssetsOk = dataOk && jillOk;

    /* Missing audio only silences RE sounds; it never disables SR. Without the
     * RE1 data SR is off, and an open SDL device would be a difference from
     * plain pc-port. The device itself opens lazily (SrAudio_Init only arms
     * it), after the game's SpuInit has claimed its own output. */
    audioOk = g_SrAssetsOk ? SrAudio_Init() : 0;

    if (g_SrAssetsOk)
    {
        SrCtl_Reset();
        SrZombie_Init();
    }

    SH_DBG("[SR] init: re1 root '%s' data=%d jill=%d audio=%d -> %s",
           dataOk ? SrData_Root() : "(unresolved)", dataOk, jillOk, audioOk,
           g_SrAssetsOk ? "ACTIVE" : "inactive (plain pc-port)");
}

void Sr_Shutdown(void)
{
    if (!g_SrCfgEnabled)
        return;
    SrAudio_Shutdown();
    SrData_Shutdown();
    g_SrAssetsOk = 0;
}

int Sr_Active(void)
{
    /* Attract demos replay input recorded against Harry's PSX state machine. */
    return g_SrCfgEnabled && g_SrAssetsOk && !(g_SysWork.sysFlags & SysFlag_DemoActive);
}

void Sr_FrameBegin(void)
{
    int32_t ticks;

    if (!Sr_Active())
        return;

    g_SrFrame++;
    SrPad_Latch();

    /* g_DeltaTime here is the value this frame's update will use: MainLoop
     * computes it after the previous update (game_main.c ~:3018/:3128).
     * BgmStatusFlag_Pause does not zero it (only the console freeze does, and
     * only when the pause flag is clear), so menus keep ticking while frozen. */
    s_tickAcc += (int32_t)g_DeltaTime * SR_TICK_HZ;
    ticks      = s_tickAcc / 4096;
    s_tickAcc -= ticks * 4096;
    if (ticks > 4)
        ticks = 4;
    if (ticks < 0)
        ticks = 0;

    /* Ticks nobody consumed last frame are dropped, not banked: a scripted
     * scene must never release a burst of RE ticks when control returns. */
    g_SrTicksDue = ticks;

    g_SrPlayer.drove = 0;
}

void SrCore_FreezeWorld(void)
{
    /* SysState_GamePaused_Update pattern (game_sys_states.c:606-640): MainLoop
     * clears bgmStatusFlags every frame, so the pause flag must be re-set every
     * frame the menu is up. */
    g_SysWork.bgmStatusFlags |= BgmStatusFlag_Pause;
    g_PsxPresentLastFrame = 1;
    s_frozen              = 1;
}

void SrCore_ReleaseWorld(void)
{
    /* MainLoop waits for a tick that drew before dropping the frozen frame
     * (avoids one bare fog-colored frame). */
    if (s_frozen)
    {
        g_PcFreezeReleasePending = 1;
        s_frozen                 = 0;
    }
}

static void SrCore_SwallowSh(void)
{
    g_Controller0->clickedBtnFlags = 0;
    g_Controller0->pulsedBtnFlags  = 0;
}

/* Common tail of both menu hosts. Returns 1 while a menu is up. */
static int SrCore_MenuPost(void)
{
    if (SrItems_MenuOpen())
    {
        SrCore_FreezeWorld();
        SrCore_SwallowSh();
        s_menuWasOpen = 1;
        return 1;
    }
    if (s_menuWasOpen)
    {
        s_menuWasOpen = 0;
        SrCore_ReleaseWorld();
        /* The confirm that closed the menu is still held; it must not read as
         * a fresh fire/interact press on the first gameplay tick. */
        SrPad_Prime();
        /* SyncWeaponModel runs on menu close (recon 4.5): the equipped weapon
         * may have changed. */
        SrCtl_SyncWeaponModel();
    }
    return 0;
}

/* Script/cutscene owns Harry: no RE gameplay ticks from H3, Sr_PlayerPostUpdate
 * runs them as the puppet mimic instead. */
static int SrCore_PuppetCondition(void)
{
    s32 state = g_SysWork.playerWork.extra.state;

    if (g_Player_DisableControl)
        return 1;
    return !(state == PlayerState_Idle || state == PlayerState_None || state == PlayerState_Combat);
}

int Sr_GameplayFrame(void)
{
    int n;

    if (!Sr_Active())
        return 0;

    /* Gameplay again means any save screen is closed: no ribbon stays owed and
     * items[] must be back in SR's shape even if a write never reached its
     * completion hook. */
    Sr_SaveSessionEnd();
    Sr_SaveWriteBackUndo();

    /* Back in gameplay after an RE death went to GameOver: the continue path
     * reloaded the world, so restart the RE player from what SH restored. */
    if (g_SrPlayer.deathStage >= 3)
    {
        SH_DBG("[SR] gameplay resumed after death stage %d: resetting RE player", g_SrPlayer.deathStage);
        SrCtl_Reset();
        SrHealth_SyncFromSh(&g_SysWork.playerWork.player);
        s_menuWasOpen = 0;
        SrCore_ReleaseWorld();
    }

    if (SrCore_PuppetCondition() && g_SrPlayer.deathStage == 0 && !SrItems_MenuOpen())
        return 0;

    g_SrGameplayFrameTag = g_SrFrame;

    n            = g_SrTicksDue;
    g_SrTicksDue = 0;
    while (n-- > 0)
    {
        SrPad_Tick();
        g_SrPlayer.reTicks++;

        if (g_SrPlayer.deathStage >= 1)
        {
            SrHealth_DeathTick();
            SrZombie_Tick();
        }
        else if (SrItems_MenuOpen())
        {
            SrItems_MenuTick();
        }
        else if ((g_SrPad.pressed & SR_PAD_STATUS) && !SrCtl_IsAiming() && !SrZombie_JillHeld())
        {
            /* The toggle tick runs nothing else (upstream MovePlayer returns). */
            SrItems_ToggleStatus();
        }
        else
        {
            /* Held by a zombie, Jill's pose and place belong to the grab. */
            if (!SrZombie_JillHeld())
                SrCtl_GameplayTick();
            SrZombie_Tick();
        }
        SrUi_Tick();
    }

    if (!SrItems_MenuOpen())
        SrZombie_Frame();

    /* SrHealth_Mirror keeps SH health above zero, so neither Player_IsBusy nor
     * the health <= 0 gate below this hook sees Jill dying: without this a
     * notebook, door or touch trigger could save or load mid-death. The world
     * keeps running (RE1 does not freeze for the fall); only SH's events and
     * menus stop. Stage 3 has already set SysState_GameOver. */
    if (g_SrPlayer.deathStage >= 1)
    {
        SrCore_SwallowSh();
        return 1;
    }

    if (SrCore_MenuPost())
        return 1;

    /* Event_Update would turn the fire press into a pickup/door/examine, and
     * RE1 opens neither the status screen nor the map while aiming (SH's own
     * Player_IsAttacking gate reads the upper/lower states SR keeps at None). */
    if (SrCtl_IsAiming())
    {
        const s_ControllerConfig* cfg = &g_GameWorkPtr->config.controllerConfig;

        g_Controller0->clickedBtnFlags &= ~(u32)(cfg->action | cfg->map | cfg->item);
    }

    return 0;
}

int Sr_RunMenuFrame(void)
{
    int n;

    if (!Sr_Active())
        return 0;

    n            = g_SrTicksDue;
    g_SrTicksDue = 0;
    while (n-- > 0)
    {
        SrPad_Tick();
        g_SrPlayer.reTicks++;
        if (SrItems_MenuOpen())
            SrItems_MenuTick();
        SrUi_Tick();
    }

    if (SrCore_MenuPost())
        return 1;
    if (SrUi_MsgActive())
    {
        SrCore_FreezeWorld();
        SrCore_SwallowSh();
        s_menuWasOpen = 1;
        return 1;
    }
    return 0;
}

void Sr_NewGame(void)
{
    if (!Sr_Active())
        return;
    SrCtl_Reset();
    SrItems_NewGame();
    SrZombie_Reset();
    s_menuWasOpen = 0;
    s_tickAcc     = 0;
}

/* ---- console ---------------------------------------------------------- */

static const char* SrCore_SkipWs(const char* s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

static int SrCore_Word(const char** ps, const char* w)
{
    size_t n = strlen(w);
    const char* s = *ps;

    if (strncmp(s, w, n) == 0 && (s[n] == '\0' || s[n] == ' ' || s[n] == '\t'))
    {
        *ps = SrCore_SkipWs(s + n);
        return 1;
    }
    return 0;
}

int Sr_ConsoleCmd(const char* args, char* out, int outSize)
{
    const char* s;

    if (out == NULL || outSize <= 0)
        return 0;
    out[0] = '\0';
    if (args == NULL)
        args = "";
    s = SrCore_SkipWs(args);

    if (!Sr_Active())
    {
        snprintf(out, (size_t)outSize, "sr: inactive (silentresident=%d, assets %s)",
                 g_SrCfgEnabled, g_SrAssetsOk ? "ok" : "missing");
        return 1;
    }

    if (*s == '\0' || SrCore_Word(&s, "help"))
    {
        snprintf(out, (size_t)outSize,
                 "sr give <reId> <qty> | hp <n> | kill | status | where | range <reUnits> | zombie [spawn|clear]");
        return 1;
    }
    if (SrCore_Word(&s, "zombie"))
        return SrZombie_ConsoleCmd(s, out, outSize);
    if (SrCore_Word(&s, "give"))
    {
        char*  end;
        long   id  = strtol(s, &end, 0);
        long   qty = 1;
        SrSlot slot;

        if (end == s || id <= 0 || id >= SR_RE_ITEM_COUNT)
        {
            snprintf(out, (size_t)outSize, "sr give: bad item id");
            return 1;
        }
        s = SrCore_SkipWs(end);
        if (*s != '\0')
            qty = strtol(s, &end, 0);
        if (qty < 0)
            qty = 0;
        if (qty > SR_STACK_MAX)
            qty = SR_STACK_MAX;
        memset(&slot, 0, sizeof(slot));
        slot.reId = (uint8_t)id;
        slot.qty  = (uint8_t)qty;
        snprintf(out, (size_t)outSize, "sr give 0x%02lX x%ld: %s", id, qty,
                 SrItems_Add(slot) ? "ok" : "inventory and box full");
        return 1;
    }
    if (SrCore_Word(&s, "hp"))
    {
        long hp = strtol(s, NULL, 0);

        if (g_SrPlayer.deathStage != 0)
        {
            snprintf(out, (size_t)outSize, "sr hp: dead (stage %d)", g_SrPlayer.deathStage);
            return 1;
        }
        if (hp <= 0)
        {
            SrHealth_Kill(&g_SysWork.playerWork.player, &g_SysWork.playerWork.extra);
        }
        else
        {
            SrCtl_SetHp((int)hp);
        }
        snprintf(out, (size_t)outSize, "sr hp: %d/%d", g_SrPlayer.hp, g_SrPlayer.maxHp);
        return 1;
    }
    if (SrCore_Word(&s, "kill"))
    {
        if (g_SrPlayer.deathStage == 0)
            SrHealth_Kill(&g_SysWork.playerWork.player, &g_SysWork.playerWork.extra);
        snprintf(out, (size_t)outSize, "sr kill: death stage %d", g_SrPlayer.deathStage);
        return 1;
    }
    if (SrCore_Word(&s, "range"))
    {
        long r = strtol(s, NULL, 0);

        if (r > 0)
            g_SrAimRangeRe = (int)r;
        snprintf(out, (size_t)outSize, "sr range: auto-target %d RE units", g_SrAimRangeRe);
        return 1;
    }
    if (SrCore_Word(&s, "status"))
    {
        snprintf(out, (size_t)outSize,
                 "sr: bhv 0x%02X ph %d ang 0x%03X spd %d hp %d/%d st %d wpn %d qty %d slots %d aim %d tgt %d death %d puppet %d",
                 g_SrPlayer.behavior, g_SrPlayer.phase, g_SrPlayer.angle & 0xFFF, g_SrPlayer.speed,
                 g_SrPlayer.hp, g_SrPlayer.maxHp, SrCtl_HealthStatus(), SrItems_EquippedReWeapon(),
                 SrItems_EquippedQty(), g_SrInv.used, g_SrPlayer.aimLock, g_SrPlayer.aimTarget,
                 g_SrPlayer.deathStage, g_SrPlayer.puppet);
        return 1;
    }
    if (SrCore_Word(&s, "where"))
    {
        s_SubCharacter* p = &g_SysWork.playerWork.player;

        snprintf(out, (size_t)outSize,
                 "sr: pos %.3f %.3f %.3f m  SH yaw 0x%03X  RE yaw 0x%03X (SH->RE 0x%03X)  map %d",
                 p->position.vx / 4096.0, p->position.vy / 4096.0, p->position.vz / 4096.0,
                 p->rotation.vy & 0xFFF, g_SrPlayer.angle & 0xFFF, Sr_ReYawFromSh(p->rotation.vy),
                 (int)g_SavegamePtr->mapIdx);
        return 1;
    }

    snprintf(out, (size_t)outSize, "sr: unknown command (try 'sr help')");
    return 0;
}
