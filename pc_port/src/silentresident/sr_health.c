/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident health: RE1 HP (96) fed by SH's own damage values, the SH
 * health mirror, and death stages 1-2 (PlayerAnimations 0x459be0 death fall,
 * state 0x00495270; recon_re1_gameplay 15). Stage 3+ (YOU DIED display, RE
 * title) belongs to ui. */
#include <limits.h>

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/player.h"
#include "bodyprog/savegame.h"
#include "bodyprog/map/map.h"
#include "bodyprog/chara/chara.h"
#include "sh_log.h"

#include "sr.h"
#include "sr_control_internal.h"

#define SR_DEATH_COUNTDOWN 90   /* ticks of stage 1 */
#define SR_DEATH_SLIDE     15   /* RE units per tick to Jill's right while falling */
#define SR_DEATH_THUD_FRAME 0x19

/* Last value SR wrote to player->health. Anything else found there was written
 * by SH (save load, continue, cheats, the MAP0_S00 wake-up) and is adopted. */
static int32_t s_lastMirror = INT_MIN;

void SrHealth_ResetMirror(void)
{
    s_lastMirror = INT_MIN;
}

static void SrHealth_Mirror(void)
{
    s_SubCharacter* pl = &g_SysWork.playerWork.player;
    int32_t         h  = (int32_t)(((int64_t)g_SrPlayer.hp * Q12(100.0f)) / SR_MAX_HP);

    /* Never let SH's own death trigger: SR runs the RE death instead. Enemy AI,
     * the heartbeat tiers and BGM still see a proportional value. */
    if (h < Q12(1.0f))
        h = Q12(1.0f);
    pl->health   = h;
    s_lastMirror = h;
}

void SrHealth_SyncFromSh(struct _SubCharacter* player)
{
    SrPlayer* p = &g_SrPlayer;
    int32_t   h;
    int       hp;

    if (player == NULL || p->deathStage != 0)
        return;
    h = player->health;
    if (h == s_lastMirror)
        return;

    if (h <= 0)
    {
        /* nothing adopted yet (fresh reset): not a kill, SH has not set up the player */
        if (s_lastMirror == INT_MIN)
            return;
        if (g_SrCfgDebug)
            SH_DBG("[SR] SH health %d written outside SR -> RE death", (int)h);
        SrHealth_Kill(player, &g_SysWork.playerWork.extra);
        return;
    }

    hp = (int)(((int64_t)h * SR_MAX_HP + Q12(100.0f) - 1) / Q12(100.0f));
    if (hp > p->maxHp)
        hp = p->maxHp;
    if (hp < 1)
        hp = 1;
    if (g_SrCfgDebug)
        SH_DBG("[SR] adopting SH health %d -> RE hp %d", (int)h, hp);
    p->hp = (int16_t)hp;
    SrHealth_Mirror();
}

void SrCtl_SetHp(int hp)
{
    SrPlayer* p = &g_SrPlayer;

    if (!Sr_Active())
        return;
    if (hp > p->maxHp)
        hp = p->maxHp;
    if (hp < 0)
        hp = 0;
    p->hp = (int16_t)hp;
    if (hp > 0)
        SrHealth_Mirror();
    else if (p->deathStage == 0)
        SrHealth_Kill(&g_SysWork.playerWork.player, &g_SysWork.playerWork.extra);
}

int SrCtl_HealthStatus(void)
{
    const SrPlayer* p = &g_SrPlayer;
    int             q = p->maxHp >> 2;
    int             s;

    if (p->poison)
        return 4;
    if (p->hp <= 0 || q <= 0)
        return 0;
    s = (p->hp - 1) / q;
    if (s > 3)
        s = 3;
    return s;
}

int SrCtl_IsDead(void)
{
    return g_SrPlayer.hp <= 0 || g_SrPlayer.deathStage != 0;
}

void SrHealth_Kill(struct _SubCharacter* player, struct _PlayerExtra* extra)
{
    SrPlayer* p = &g_SrPlayer;
    int       i;

    if (p->deathStage != 0 || player == NULL || extra == NULL)
        return;

    p->hp       = 0;
    p->poison   = 0;
    p->hurtPending = 0;
    p->shotPending = 0;
    g_SavegamePtr->healthSaturation = Q12(0.0f);

    if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S00)
    {
        /* The intro alley nightmare must die SH's way: PlayerState_Death there
         * sets EventFlag_25 and wakes Harry in the cafe (player_control.c
         * :3902-3914). Same entry as the vanilla tail of Player_ReceiveDamage;
         * Jill mimics it as the puppet (BODY 4). */
        SH_DBG("[SR] RE hp 0 in MAP0_S00: handing the death to SH's scripted wake-up");
        player->field_40 = NO_VALUE;
        for (i = 0; i < 4; i++)
            g_SysWork.npcIdxs[i] = NO_VALUE;
        player->health = Q12(0.0f);
        s_lastMirror   = Q12(0.0f);
        Player_ExtraStateSet(player, extra, PlayerState_Death);
        return;
    }

    /* death state 0 -> 1 */
    SH_DBG("[SR] RE death");
    p->deathStage     = 1;
    p->deathCountdown = SR_DEATH_COUNTDOWN;
    p->deathFall      = 1;
    p->deathFade      = 0;
    p->behavior       = SR_BHV_IDLE;
    p->phase          = 0;
    p->aimflags       = 0;
    p->speed          = 0;
    p->moveBack       = 0;
    SrCtl_SetSpeedCur(0);
    SrGun_DropLock();
    SrCtl_NewMotion(4);
    SrAudio_Play(SR_SFX_DEATH);
    SrHealth_Mirror();
}

void SrHealth_DeathTick(void)
{
    SrPlayer* p = &g_SrPlayer;
    SrAnim*   a = &g_SrJillAnim;

    p->speed    = 0;
    p->moveBack = 0;

    if (p->deathStage == 1)
    {
        if (p->deathFall == 1)
        {
            if (a->frame == SR_DEATH_THUD_FRAME && a->timing <= 1)
                SrAudio_Play(SR_SFX_BODY_THUD);
            /* BODY 4: 30 frames at timing 2 */
            if (SrCtl_JointMove(1, 0, 0x400))
                p->deathFall = 2;
            /* sideways slide (Sr_PlayerTick turns heading 90 deg right) */
            SrCtl_SetSpeedCur(SR_DEATH_SLIDE);
            SrCtl_AddSpeed(0);
        }
        else if (p->deathFall == 2)
        {
            /* KAGE.TIM blood decal under the body: no SR decal renderer yet */
            if (g_SrCfgDebug)
                SH_DBG("[SR] death: blood decal point (not drawn)");
            p->deathFall = 3;
        }

        if (--p->deathCountdown <= 0)
        {
            p->deathStage = 2;
            p->deathFade  = 0;
        }
        return;
    }

    if (p->deathStage == 2)
    {
        /* white fade, drawn by ui from deathFade */
        p->deathFade += 0x100;
        if (p->deathFade >= 0x8000)
        {
            p->deathFade  = 0x8000;
            p->deathStage = 3;
            SysWork_StateSetNext(SysState_GameOver);
            SrUi_DeathBegin();
        }
    }
}

/* Hook H9: after Player_ReceiveDamage's DisableControl/DisableDamage early-out
 * (player_control.c :10043), so cutscene invulnerability still holds. Always
 * handled while SR is active: SH's flinch/grab/knockback/death states never
 * run for Jill. */
int Sr_ReceiveDamage(struct _SubCharacter* player, struct _PlayerExtra* extra)
{
    SrPlayer* p = &g_SrPlayer;
    s32       attack;
    q19_12    amount;
    q19_12    deducted;
    q19_12    effect;
    int       reDmg = 0;

    if (!Sr_Active() || player == NULL || extra == NULL)
        return 0;

    attack = player->attackReceived;
    amount = player->damage.amount;

    if (amount <= Q12(0.0f) && attack == NO_VALUE)
        return 1;

    if (p->deathStage != 0 || extra->state == PlayerState_Death || extra->state == PlayerState_InstantDeath)
    {
        Chara_DamageClear(player);
        player->attackReceived = NO_VALUE;
        return 1;
    }

    /* Vanilla deduction (player_control.c ~:10419-10470), same order and
     * side effects; SH damage values stay unscaled apart from SH's own rules. */
    if (amount != Q12(0.0f))
    {
        extern int g_PcGodMode;
        extern void Pc_Rando_OnDamageTaken(s32 amount);

        if (g_PcGodMode)
            amount = Q12(0.0f);

        if (g_SavegamePtr->mapIdx == MapIdx_MAP0_S00)
        {
            deducted = amount * 2;
            effect   = amount;
        }
        else
        {
            switch (g_SavegamePtr->gameDifficulty)
            {
                case GameDifficulty_Easy:
                    amount = (amount * 3) >> 2;
                    break;
                case GameDifficulty_Hard:
                    amount = (amount * 6) >> 2;
                    break;
                default:
                    break;
            }
            deducted = amount;
            effect   = amount;
        }

        Pc_Rando_OnDamageTaken(effect);
        func_800893D0(effect);

        /* SH Q12(100) scale -> RE 96 scale, rounded up so every landed hit costs HP */
        if (deducted > 0)
        {
            reDmg = (int)(((int64_t)deducted * SR_MAX_HP + Q12(100.0f) - 1) / Q12(100.0f));
            if (reDmg < 1)
                reDmg = 1;
        }
    }

    /* Split Head's swallow and other instant kills */
    if (attack == 47)
        reDmg = p->hp;

    /* Grabs (49/54/56/66) are plain hits, as Pc_GrabGuard's fallback does when
     * a map cannot animate them (~:10261-10285): RE1 has no grab states. */

    if (g_SrCfgDebug)
        SH_DBG("[SR] damage attack %d amount %d -> RE %d (hp %d -> %d)", (int)attack, (int)player->damage.amount,
               reDmg, p->hp, p->hp - reDmg);

    Chara_DamageClear(player);
    player->attackReceived = NO_VALUE;

    if (p->behavior != SR_BHV_HURT)
        p->hurtPending = 1;

    if (reDmg > 0)
    {
        int hp = p->hp - reDmg;

        if (hp <= 0)
        {
            SrHealth_Kill(player, extra);
        }
        else
        {
            p->hp = (int16_t)hp;
            SrHealth_Mirror();
        }
    }
    return 1;
}
