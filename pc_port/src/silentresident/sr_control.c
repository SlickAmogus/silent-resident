/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident tank controls: RE1 player behaviours 0x00-0x0D ported from
 * the RE1 PC decomp (src/game/PlayerAnimations.cpp), the SH motion contract
 * (recon_sh_player 3 + 10 Hook A) and the cutscene puppet mimic.
 *
 * Decomp names are kept on each handler. Where the decomp and Resident Doom's
 * main.zs differ (release-tick translation, footstep frames) the decomp wins. */
#include <string.h>

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/player.h"
#include "bodyprog/anim.h"
#include "bodyprog/chara/chara.h"
#include "bodyprog/collision/ray.h"
#include "bodyprog/screen/screen_data.h"
#include "maps/characters/harry.h"
#include "sh_log.h"

#include "sr.h"
#include "sr_control_internal.h"

SrPlayer g_SrPlayer;

int g_SrAimRangeRe = SR_ENEMY_RANGE_RE;

/* Decomp move_speed_current. Persistent: the release ticks of walk/back-step
 * translate with the previous tick's value, and the run stop slide decays it. */
static int16_t s_speedCur;
static uint8_t s_runStop; /* decomp unk_bc */

/* Puppet mimic state */
enum
{
    SR_MIMIC_NONE = 0,
    SR_MIMIC_IDLE,
    SR_MIMIC_WALK,
    SR_MIMIC_RUN,
    SR_MIMIC_BACK,
    SR_MIMIC_DEATH
};
static uint8_t s_mimicKind;
static uint8_t s_mimicHold;

/* Last yaw Sr_PlayerTick wrote. Any other value found in rotation.vy was set
 * by SH (save load :1385, room/door warps, map scripts) and is adopted. */
static int32_t s_lastShYaw = -1;

/* ---- small helpers ----------------------------------------------------- */

void SrCtl_Rotate(int inc)
{
    g_SrPlayer.angle = (int16_t)((g_SrPlayer.angle + inc) & 0xFFF);
}

void SrCtl_SetSpeedCur(int s)
{
    s_speedCur = (int16_t)s;
}

int SrCtl_SpeedCur(void)
{
    return s_speedCur;
}

void SrCtl_AddSpeed(int dirOffset)
{
    g_SrPlayer.speed    = s_speedCur;
    g_SrPlayer.moveBack = (dirOffset == 0x800);
}

int SrCtl_IsGunWeapon(int w)
{
    return w == SR_WPN_BERETTA || w == SR_WPN_SHOTGUN || w == SR_WPN_PYTHON;
}

int SrCtl_AngleDelta(int a, int b)
{
    return ((b - a + 0x800) & 0xFFF) - 0x800;
}

void SrCtl_NewMotion(int motion)
{
    SrAnim_NewMotion(&g_SrJillAnim, motion);
}

int SrCtl_JointMove(int body, int reverse, int step)
{
    const SrBank* bank = body ? SrJill_BodyBank() : SrJill_WeaponBank();
    SrAnim*       a    = &g_SrJillAnim;

    /* A motion the loaded bank lacks (e.g. a Python blend target past the end
     * of BODY) must still let the behaviour FSMs progress: act as a one-slot
     * motion that wraps every call and still burns the blend counter. */
    if (bank == NULL || bank->emr == NULL || a->motion >= bank->motionCount ||
        SrAnim_MotionLength(bank, a->motion) <= 0)
    {
        if (g_SrCfgDebug)
            SH_DBG("[SR] JointMove: motion %d missing in %s bank", a->motion, body ? "BODY" : "weapon");
        if (a->timing > 1)
        {
            a->timing--;
            return 0;
        }
        if (a->blend > 0)
            a->blend--;
        a->frame = 0;
        return 1;
    }
    return SrAnim_JointMove(a, bank, reverse, step);
}

static void SrCtl_Step(SrSfx s)
{
    SrAudio_Play(s);
}

/* ---- enemy queries (filter = pc_combat.c Pc_AimAssistFind) -------------- */

int SrCtl_NpcCount(void)
{
    return (int)ARRAY_SIZE(g_SysWork.npcs);
}

int SrCtl_NpcIsLiveEnemy(int idx)
{
    const s_SubCharacter* npc;

    if (idx < 0 || idx >= SrCtl_NpcCount())
        return 0;
    npc = &g_SysWork.npcs[idx];
    if (npc->model.charaId < Chara_AirScreamer || npc->model.charaId >= Chara_LockerDeadBody)
        return 0;
    if (npc->health <= Q12(0.0f))
        return 0;
    return npc->collision.state >= CharaCollisionState_2;
}

static void SrCtl_NpcCenter(int idx, int32_t* x, int32_t* z)
{
    const s_SubCharacter* npc = &g_SysWork.npcs[idx];

    *x = npc->position.vx + npc->collision.shapeOffsets.box.vx;
    *z = npc->position.vz + npc->collision.shapeOffsets.box.vz;
}

static uint32_t SrCtl_Isqrt64(uint64_t v)
{
    uint64_t r = 0;
    uint64_t b = (uint64_t)1 << 62;

    while (b > v)
        b >>= 2;
    while (b != 0)
    {
        if (v >= r + b)
        {
            v -= r + b;
            r  = (r >> 1) + b;
        }
        else
        {
            r >>= 1;
        }
        b >>= 2;
    }
    return (uint32_t)r;
}

static int32_t SrCtl_NpcDistQ12(int idx)
{
    const s_SubCharacter* p = &g_SysWork.playerWork.player;
    int32_t cx, cz;
    int64_t dx, dz;

    SrCtl_NpcCenter(idx, &cx, &cz);
    dx = (int64_t)cx - p->position.vx;
    dz = (int64_t)cz - p->position.vz;
    return (int32_t)SrCtl_Isqrt64((uint64_t)(dx * dx + dz * dz));
}

int32_t SrCtl_NpcDistRe(int idx)
{
    return Sr_Q12ToRe(SrCtl_NpcDistQ12(idx));
}

int SrCtl_NpcYawRe(int idx)
{
    const s_SubCharacter* p = &g_SysWork.playerWork.player;
    int32_t cx, cz;

    SrCtl_NpcCenter(idx, &cx, &cz);
    /* Same ratan2(x, z) convention Player_CombatUpdate aims with. */
    return Sr_ReYawFromSh(ratan2(cx - p->position.vx, cz - p->position.vz) & 0xFFF);
}

int SrCtl_NpcVisible(int idx)
{
    const s_SubCharacter* p   = &g_SysWork.playerWork.player;
    const s_SubCharacter* npc = &g_SysWork.npcs[idx];
    s_RayTrace tr;
    VECTOR3    from, to;
    int32_t    dist, radius;

    /* Chest to the enemy's collision axis at its body mid-height (+Y down). */
    from.vx = p->position.vx;
    from.vy = p->position.vy - Q12(1.2f);
    from.vz = p->position.vz;
    SrCtl_NpcCenter(idx, &to.vx, &to.vz);
    to.vy = npc->position.vy + ((npc->collision.box.top + npc->collision.box.height) / 2);

    dist   = SrCtl_NpcDistQ12(idx);
    radius = npc->collision.cylinder.field_2;
    if (dist <= 0)
        return 1;
    /* Pc_AimAssistFind occlusion rule: a wall hit short of the enemy's body. */
    if (Ray_TraceQuery(&tr, &from, &to) && tr.hitDistance < dist - radius)
        return 0;
    return 1;
}

int SrCtl_EnemyInView(int halfAngle, int32_t maxDistRe)
{
    int i;

    for (i = 0; i < SrCtl_NpcCount(); i++)
    {
        int d;

        if (!SrCtl_NpcIsLiveEnemy(i))
            continue;
        if (SrCtl_NpcDistRe(i) > maxDistRe)
            continue;
        d = SrCtl_AngleDelta(g_SrPlayer.angle, SrCtl_NpcYawRe(i));
        if (d < -halfAngle || d > halfAngle)
            continue;
        if (!SrCtl_NpcVisible(i))
            continue;
        return 1;
    }
    return 0;
}

/* ---- state ------------------------------------------------------------- */

int SrCtl_IsAiming(void)
{
    return g_SrPlayer.behavior >= SR_BHV_GUN_RAISE && g_SrPlayer.behavior <= SR_BHV_GUN_RELOAD;
}

void SrCtl_Reset(void)
{
    SrPlayer* p = &g_SrPlayer;
    int16_t   angle = p->angle;

    memset(p, 0, sizeof(*p));
    p->angle      = angle;
    p->aimTarget  = -1;
    p->hp         = SR_MAX_HP;
    p->maxHp      = SR_MAX_HP;
    p->behavior   = SR_BHV_IDLE;
    p->phase      = 0;
    s_speedCur    = 0;
    s_runStop     = 0;
    s_mimicKind   = SR_MIMIC_NONE;
    s_mimicHold   = 0;
    s_lastShYaw   = -1;

    SrAnim_Reset(&g_SrJillAnim);
    SrJill_SetVisibleWeapon(SR_WPN_NONE);
    SrCtl_NewMotion(0);
    SrHealth_ResetMirror();
}

/* SyncWeaponModel (recon_re1_gameplay 4.5; upstream SyncWeaponModel). */
void SrCtl_SyncWeaponModel(void)
{
    SrPlayer* p = &g_SrPlayer;

    if (!Sr_Active() || p->deathStage != 0)
        return;

    SrJill_SetVisibleWeapon(SrItems_EquippedReWeapon());
    p->behavior = SR_BHV_IDLE;
    p->phase    = 0;
    p->aimflags = 0;
    SrGun_DropLock();
    p->speed    = 0;
    p->moveBack = 0;
    s_speedCur  = 0;
    SrCtl_NewMotion(0);
    SrCtl_JointMove(1, 0, 0x400);
    g_SrJillAnim.blend = 0;
}

/* ---- behaviours -------------------------------------------------------- */

/* player_behavior_00_idle 0x00495960 */
static void SrCtl_Idle(void)
{
    SrPlayer* p = &g_SrPlayer;

    switch (p->phase)
    {
        case 0:
            p->phase     = 1;
            p->idleTicks = 100;
            s_speedCur   = 0;
            SrCtl_NewMotion(0);
            /* fall through */
        case 1:
            SrCtl_JointMove(1, 0, 0x400);
            /* The decomp also waits on a g_message_flags bit (no message up);
             * SR messages freeze gameplay, so it always holds here. */
            if (--p->idleTicks == 0)
            {
                p->phase = 2;
                SrCtl_NewMotion(0);
            }
            break;

        case 2:
            if (SrCtl_JointMove(0, 0, 0x400))
            {
                p->phase = 3;
                SrCtl_NewMotion(1);
            }
            break;

        case 3:
            SrCtl_JointMove(0, 0, 0x400);
            break;

        default:
            break;
    }
}

/* player_ctrl_behavior_walk 0x00495a70 (behaviours 1-3) */
static void SrCtl_Walk(void)
{
    /* Jill's half of the decomp's per-character table (id & 1 == 1). */
    static const uint8_t kWalk[4] = { 0x14, 0x16, 0x0F, 0x0F };
    SrPlayer* p = &g_SrPlayer;
    uint8_t   f;

    if (!(g_SrPad.pad & SR_PAD_FWD))
        p->phase = 2;

    if (p->phase == 0)
    {
        SrCtl_NewMotion(2);
        p->phase = 1;
    }
    else if (p->phase != 1)
    {
        if (p->phase == 2)
        {
            p->behavior = SR_BHV_IDLE;
            p->phase    = 0;
            SrCtl_Step(SR_SFX_STEP_A);
        }
        /* release tick still moves with the last stride speed */
        SrCtl_AddSpeed(0);
        return;
    }

    if (g_SrPad.pad & SR_PAD_RUN)
    {
        p->behavior = SR_BHV_RUN;
        p->phase    = 0;
    }

    f = g_SrJillAnim.frame;
    if (f == 0x08)
        SrCtl_Step(SR_SFX_STEP_A);
    if (f == 0x16)
        SrCtl_Step(SR_SFX_STEP_B);

    s_speedCur = 0x5D;
    if ((uint8_t)(f - kWalk[0]) < 7)
        s_speedCur = (int16_t)(0x5D - kWalk[2]);
    if ((uint8_t)(f - 7) < 7)
        s_speedCur -= kWalk[2];
    if ((uint8_t)(f - kWalk[1]) < 3)
        s_speedCur -= kWalk[3];
    if ((uint8_t)(f - 9) < 3)
        s_speedCur -= kWalk[3];

    SrCtl_JointMove(0, 0, 0x400);
    SrCtl_AddSpeed(0);
}

/* player_ctrl_behavior_back 0x00495c90 (behaviours 4/5: turn in place) */
static void SrCtl_Turn(void)
{
    SrPlayer* p = &g_SrPlayer;

    if (!(g_SrPad.pad & (SR_PAD_RIGHT | SR_PAD_LEFT)))
        p->phase = 2;

    if (p->phase == 0)
    {
        SrCtl_NewMotion(2);
        s_speedCur = 1;
        p->phase   = 1;
    }
    else if (p->phase != 1)
    {
        if (p->phase == 2)
        {
            p->behavior = SR_BHV_IDLE;
            p->phase    = 0;
            SrCtl_Step(SR_SFX_STEP_A);
        }
        return;
    }

    if (g_SrJillAnim.frame == 0x08)
        SrCtl_Step(SR_SFX_STEP_A);
    if (g_SrJillAnim.frame == 0x16)
        SrCtl_Step(SR_SFX_STEP_B);

    SrCtl_JointMove(0, 0, 0x400);
}

/* player_ctrl_behavior_run 0x00495ed0 (behaviours 6/7/8: the BACK-STEP,
 * misnamed in the decomp). */
static void SrCtl_BackStep(void)
{
    SrPlayer* p = &g_SrPlayer;
    SrAnim*   a = &g_SrJillAnim;
    uint8_t   f;

    if (!(g_SrPad.pad & SR_PAD_BACK))
        p->phase = 2;

    if (p->phase == 0)
    {
        /* motion deliberately untouched: the scan below picks it */
        p->phase = 1;
        a->blend  = 3;
        a->frame  = 0;
        a->timing = 0;
    }
    else if (p->phase != 1)
    {
        if (p->phase == 2)
        {
            p->behavior = SR_BHV_IDLE;
            p->phase    = 0;
            SrCtl_Step(SR_SFX_STEP_A);
        }
        SrCtl_AddSpeed(0x800);
        return;
    }

    f = a->frame;
    if (!SrCtl_EnemyInView(0x200, SR_ENEMY_RANGE_RE))
    {
        if (a->motion != 3)
            SrCtl_NewMotion(3);
        if (f == 0x08 || f == 0x16)
            SrCtl_Step(SR_SFX_STEP_A);
        /* The decomp's alternate 0x3c is dead code ((f > 4) || (f < 8) is
         * always true); kept as the shipped behaviour. */
        s_speedCur = 0x40;
    }
    else
    {
        /* guarded step facing a threat */
        if (a->motion != 2)
            SrCtl_NewMotion(2);
        if ((f == 0x07 || f == 0x1B) && a->timing == 1)
            SrCtl_Step(SR_SFX_STEP_B);
        s_speedCur = 0x3C;
    }

    SrCtl_JointMove(1, 0, 0x400);
    SrCtl_AddSpeed(0x800);
}

/* player_behavior_0d_run 0x00496110 */
static void SrCtl_Run(void)
{
    SrPlayer* p = &g_SrPlayer;
    SrAnim*   a = &g_SrJillAnim;
    uint16_t  pad = g_SrPad.pad;
    uint32_t  ang;
    uint8_t   f;

    /* pressed & 0x80 interaction: SH's Event_Update owns the action button. */

    if (p->phase < 2)
    {
        if (!(pad & SR_PAD_FWD))
            p->phase = 2;
        if ((pad & SR_PAD_AIM) && SrItems_EquippedReWeapon() != SR_WPN_NONE)
            p->phase = 2;
    }

    /* single steering expression with the decomp's intermediate mask */
    ang = ((uint32_t)(pad & SR_PAD_RIGHT) * 0x18 + (uint16_t)p->angle) & 0xFFF;
    ang = (ang + (uint32_t)((int)(pad & SR_PAD_LEFT) * -6)) & 0xFFF;
    p->angle = (int16_t)ang;

    switch (p->phase)
    {
        case 0:
            /* NewMotion inline, but with timing 1 and the stride-matched entry frame */
            f          = a->frame;
            a->timing  = 1;
            a->motion  = 3;
            a->blend   = 3;
            a->frame   = (f > 9 && f < 0x19) ? 0x0C : 1;
            p->phase   = 1;
            s_speedCur = 0xD2;
            /* fall through */
        case 1:
            if (a->frame == 0x00)
                SrCtl_Step(SR_SFX_STEP_A);
            if (a->frame == 0x0A)
                SrCtl_Step(SR_SFX_STEP_B);
            s_speedCur = 0xD2;
            SrCtl_JointMove(0, 0, 0x400);
            if (!(pad & SR_PAD_RUN))
            {
                /* back to the walk at the frame that continues this stride */
                f           = a->frame;
                p->behavior = SR_BHV_WALK;
                p->phase    = 1;
                a->frame    = (f != 0 && f < 0x0C) ? 0x19 : 0x0A;
                a->motion   = 2;
                a->blend    = 3;
            }
            break;

        case 2:
            SrCtl_NewMotion(0);
            p->phase  = 3;
            s_runStop = 0;
            /* fall through */
        case 3:
            SrCtl_JointMove(1, 0, 0x400);
            if (++s_runStop > 3)
            {
                p->behavior = SR_BHV_IDLE;
                p->phase    = 0;
                s_speedCur  = 0;
                SrCtl_Step(SR_SFX_STEP_A);
            }
            /* decelerating slide 0xb4,0x96,0x78,0x5a; the exit tick nudges -0x1e (faithful) */
            s_speedCur -= 0x1E;
            break;

        default:
            break;
    }

    p->runStop = s_runStop;
    SrCtl_AddSpeed(0);
}

/* player_input_to_behavior 0x004956a0 */
static void SrCtl_InputToBehavior(void)
{
    SrPlayer* p   = &g_SrPlayer;
    uint16_t  pad = g_SrPad.pad;
    uint16_t  prs = g_SrPad.pressed;

    /* pressed & 0x80 (doors, objects, pickups): SH's Event_Update handles the
     * action button, so the RE interaction branch is a no-op here. */

    /* The decomp raises any equipped weapon; only guns have an SR FSM (knife is
     * out of scope), so other weapons do not enter 0x12. */
    if ((pad & SR_PAD_AIM) && SrCtl_IsGunWeapon(SrItems_EquippedReWeapon()))
    {
        p->behavior = SR_BHV_GUN_RAISE;
        p->phase    = 0;
        return;
    }

    switch (pad & 0x0F)
    {
        case 0x1:
            p->behavior = SR_BHV_WALK;
            if (prs & SR_PAD_FWD)
                p->phase = 0;
            break;
        case 0x3:
            p->behavior = SR_BHV_WALK_R;
            if (prs & SR_PAD_FWD)
                p->phase = 0;
            break;
        case 0x9:
            p->behavior = SR_BHV_WALK_L;
            if (prs & SR_PAD_FWD)
                p->phase = 0;
            break;
        case 0x2:
            if (p->behavior != SR_BHV_TURN_R)
                p->phase = 0;
            p->behavior = SR_BHV_TURN_R;
            break;
        case 0x8:
            if (p->behavior != SR_BHV_TURN_L)
                p->phase = 0;
            p->behavior = SR_BHV_TURN_L;
            break;
        case 0x6:
            p->behavior = SR_BHV_BACK_R;
            if (prs & SR_PAD_BACK)
                p->phase = 0;
            break;
        case 0xC:
            p->behavior = SR_BHV_BACK_L;
            if (prs & SR_PAD_BACK)
                p->phase = 0;
            break;
        case 0x4:
            p->behavior = SR_BHV_BACK;
            if (prs & SR_PAD_BACK)
                p->phase = 0;
            break;
        default:
            break;
    }
}

/* player_ctrl_frame2 0x00495330: fixed turn increments, then the handler. */
static void SrCtl_Frame2(void)
{
    switch (g_SrPlayer.behavior)
    {
        case SR_BHV_IDLE:
            SrCtl_Idle();
            break;
        case SR_BHV_WALK:
            SrCtl_Walk();
            break;
        case SR_BHV_WALK_R:
            SrCtl_Rotate(0x28);
            SrCtl_Walk();
            break;
        case SR_BHV_WALK_L:
            SrCtl_Rotate(-0x28);
            SrCtl_Walk();
            break;
        case SR_BHV_TURN_R:
            SrCtl_Rotate(0x60);
            SrCtl_Turn();
            break;
        case SR_BHV_TURN_L:
            SrCtl_Rotate(-0x60);
            SrCtl_Turn();
            break;
        case SR_BHV_BACK_R:
            SrCtl_Rotate(0x28);
            SrCtl_BackStep();
            break;
        case SR_BHV_BACK_L:
            SrCtl_Rotate(-0x28);
            SrCtl_BackStep();
            break;
        case SR_BHV_BACK:
            SrCtl_BackStep();
            break;
        default:
            break;
    }
}

extern bool func_8007F95C(void);

/* SH's stomp/kick finisher (func_8007F95C picks a downed enemy in reach in
 * front, player_control.c:7458), which Harry's bypassed upper body would run. */
static int SrCtl_TryKick(void)
{
    SrPlayer* p = &g_SrPlayer;
    int       idx;

    if (!(g_SrPad.pressed & (SR_PAD_FIRE | SR_PAD_CHECK)) || !func_8007F95C())
        return 0;
    idx = g_SysWork.targetNpcIdx;
    g_SysWork.targetNpcIdx = NO_VALUE;
    if (idx < 0 || idx >= NPC_COUNT_MAX || SrZombie_IsZombieNpc(idx) >= 0)
        return 0;
    if (SrZombie_JillKickStep(1, NULL) < 0)
        return 0;
    p->behavior = SR_BHV_KICK;
    p->phase    = 0;
    p->kickNpc  = (int16_t)idx;
    {
        const s_SubCharacter* n  = &g_SysWork.npcs[idx];
        const s_SubCharacter* me = &g_SysWork.playerWork.player;

        p->angle = (int16_t)Sr_ReYawFromSh(ratan2(n->position.vx - me->position.vx, n->position.vz - me->position.vz) & 0xFFF);
    }
    return 1;
}

/* Hit on frame 10 of the kick-off, roughly where the heel lands. */
static void SrCtl_Kick(void)
{
    SrPlayer* p = &g_SrPlayer;
    int       frame = 0;
    int       r     = SrZombie_JillKickStep(0, &frame);

    if (p->phase == 0 && (frame >= 10 || r != 0))
    {
        p->kickPending = 1;
        p->phase       = 1;
    }
    if (r != 0)
    {
        p->behavior = SR_BHV_IDLE;
        p->phase    = 0;
        SrCtl_SyncWeaponModel();
    }
}

/* Hurt reaction: BODY 1 (20 frames), no input until it wraps. */
static void SrCtl_Hurt(void)
{
    SrPlayer* p = &g_SrPlayer;

    if (p->phase == 0)
    {
        SrCtl_NewMotion(1);
        p->phase = 1;
    }
    if (SrCtl_JointMove(1, 0, 0x400))
    {
        p->behavior = SR_BHV_IDLE;
        p->phase    = 0;
    }
}

void SrCtl_GameplayTick(void)
{
    SrPlayer* p = &g_SrPlayer;

    if (!Sr_Active())
        return;

    p->speed    = 0;
    p->moveBack = 0;

    if (p->behavior == SR_BHV_PUPPET)
    {
        p->behavior = SR_BHV_IDLE;
        p->phase    = 0;
    }

    if (p->hurtPending)
    {
        p->hurtPending = 0;
        p->behavior    = SR_BHV_HURT;
        p->phase       = 0;
        p->aimflags    = 0;
        s_speedCur     = 0;
        SrGun_DropLock();
    }

    if (p->behavior == SR_BHV_HURT)
    {
        SrCtl_Hurt();
        return;
    }
    if (p->behavior == SR_BHV_KICK)
    {
        SrCtl_Kick();
        return;
    }
    if (p->behavior == SR_BHV_RUN)
    {
        SrCtl_Run();
        return;
    }
    if (SrCtl_IsAiming())
    {
        SrGun_Tick();
        return;
    }
    if (SrCtl_TryKick())
        return;

    /* player_ctrl_frame0 0x00495320: input, then the frame-2 table. A gun
     * raise has no frame-2 entry, so its handler first runs next tick. */
    SrCtl_InputToBehavior();
    if (SrCtl_IsAiming())
        return;
    SrCtl_Frame2();
}

/* ---- SH boundary ------------------------------------------------------- */

void Sr_PlayerTick(struct _SubCharacter* player, struct _PlayerExtra* extra)
{
    SrPlayer* p = &g_SrPlayer;
    int       speed;
    int       heading;

    if (!Sr_Active() || player == NULL || extra == NULL)
        return;

    SrHealth_SyncFromSh(player);

    if (s_lastShYaw < 0 || (player->rotation.vy & 0xFFF) != s_lastShYaw)
        p->angle = (int16_t)Sr_ReYawFromSh(player->rotation.vy);

    if (p->puppet)
    {
        /* control returned from a script: restart from idle where SH left Harry */
        p->puppet   = 0;
        p->angle    = (int16_t)Sr_ReYawFromSh(player->rotation.vy);
        p->behavior = SR_BHV_IDLE;
        p->phase    = 0;
        p->speed    = 0;
        p->moveBack = 0;
        s_speedCur  = 0;
        s_mimicKind = SR_MIMIC_NONE;
        SrGun_DropLock();
    }

    /* A non-gameplay sysState (EventCallback, ReadMessage...) runs the world
     * without RE ticks: hold position instead of sliding at the last speed. */
    speed = (g_SrGameplayFrameTag == g_SrFrame) ? p->speed : 0;

    if (p->deathStage >= 1)
        heading = Q12_ANGLE(90.0f); /* death slide to Jill's right (yaw grows clockwise); speed is 0 once she lies still */
    else
        heading = p->moveBack ? Q12_ANGLE(180.0f) : 0;

    player->rotation.vy   = (q3_12)Sr_ShYawFromRe(p->angle);
    s_lastShYaw           = player->rotation.vy & 0xFFF;
    g_Player_HeadingAngle = heading;
    D_800C4550            = Sr_ReToQ12(speed) * SR_TICK_HZ;
    D_800C454C            = 0;

    extra->state          = SrCtl_IsAiming() ? PlayerState_Combat : PlayerState_None;
    extra->upperBodyState = PlayerUpperBodyState_None;
    extra->lowerBodyState = PlayerLowerBodyState_None;
    g_SysWork.playerCombat.isAiming = SrCtl_IsAiming() ? 1 : 0;
    /* SH weapon code (chainsaw hum, Player_Controller fire gates) stays idle;
     * Sr_CombatUpdate sets it only around its own dispatch. */
    g_SysWork.playerCombat.weaponAttack = NO_VALUE;

    /* Harry stays hidden but posed: camera, flashlight, particles and held-item
     * code read his bone matrices every frame. */
    player->model.anim.status = ANIM_STATUS(HarryAnim_Idle, true);
    extra->model.anim.status  = ANIM_STATUS(HarryAnim_Idle, true);

    p->drove = 1;
}

/* One puppet tick: a plausible Jill motion for what the script makes Harry do. */
static void SrCtl_MimicTick(s_SubCharacter* player, s_PlayerExtra* extra)
{
    SrPlayer* p = &g_SrPlayer;
    uint8_t   kind;
    q19_12    ms = player->moveSpeed;

    if (extra->state == PlayerState_Death || extra->state == PlayerState_InstantDeath)
        kind = SR_MIMIC_DEATH;
    else if (ms > Q12(2.5f))
        kind = SR_MIMIC_RUN;
    else if (ms > 0)
        kind = SR_MIMIC_WALK;
    else if (ms < 0)
        kind = SR_MIMIC_BACK;
    else
        kind = SR_MIMIC_IDLE;

    if (kind != s_mimicKind)
    {
        s_mimicKind = kind;
        s_mimicHold = 0;
        p->phase    = 0;
        switch (kind)
        {
            case SR_MIMIC_RUN:   SrCtl_NewMotion(3); break;
            case SR_MIMIC_WALK:  SrCtl_NewMotion(2); break;
            case SR_MIMIC_BACK:  SrCtl_NewMotion(3); break;
            case SR_MIMIC_DEATH: SrCtl_NewMotion(4); break;
            default: break;
        }
    }

    switch (kind)
    {
        case SR_MIMIC_RUN:
        case SR_MIMIC_WALK:
            SrCtl_JointMove(0, 0, 0x400);
            break;
        case SR_MIMIC_BACK:
            SrCtl_JointMove(1, 0, 0x400);
            break;
        case SR_MIMIC_DEATH:
            /* plays once: the wrap leaves the last frame applied, then hold it */
            if (!s_mimicHold && SrCtl_JointMove(1, 0, 0x400))
                s_mimicHold = 1;
            break;
        default:
            SrCtl_Idle();
            break;
    }
}

void Sr_PlayerPostUpdate(struct _SubCharacter* player, struct _PlayerExtra* extra)
{
    SrPlayer* p = &g_SrPlayer;
    int       n;

    if (!Sr_Active() || player == NULL || extra == NULL)
        return;
    if (p->drove)
        return;

    if (!p->puppet)
    {
        if (g_SrCfgDebug)
            SH_DBG("[SR] puppet: script owns Harry (state %d, disableControl %d)",
                   (int)extra->state, (int)g_Player_DisableControl);
        p->puppet   = 1;
        p->behavior = SR_BHV_PUPPET;
        p->phase    = 0;
        p->speed    = 0;
        p->moveBack = 0;
        p->aimflags = 0;
        s_speedCur  = 0;
        s_mimicKind = SR_MIMIC_NONE;
        SrGun_DropLock();
    }

    p->angle = (int16_t)Sr_ReYawFromSh(player->rotation.vy);

    n            = g_SrTicksDue;
    g_SrTicksDue = 0;
    while (n-- > 0)
    {
        /* keep pad edges current so a tap made during the scene is not
         * delivered as a fresh press when control returns */
        SrPad_Tick();
        p->reTicks++;
        SrCtl_MimicTick(player, extra);
        SrUi_Tick();
    }
}
