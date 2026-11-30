/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident guns: RE1 behaviours 0x12-0x18 (decomp player_ctrl_frame3
 * 0x00495530 and handlers 0x004578f0..0x00458ec0), the auto-target
 * (player_reticle_enemy 0x00496910) and the shot dispatch through SH's own
 * func_8008A0E4 so enemy damage, knockback and reactions stay native.
 *
 * Structure follows Resident Duke's re_gun_step (shared lock prologue);
 * frame numbers and table values come from the decomp. */
#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/player.h"
#include "bodyprog/items.h"
#include "bodyprog/chara/chara.h"
#include "sh_log.h"

#include "sr.h"
#include "sr_control_internal.h"

/* Per-weapon decomp tables, index = RE weapon id - 2 (Beretta, shotgun, Python).
 * g_weaponFireEndFrame 0x004c0d58, g_weaponFireData 0x004c0d68 (fireFrame),
 * g_weaponFireBillboard 0x004c0dd8 (ammo frame + muzzle offset from joint 14),
 * g_weaponMuzzleFlash 0x004c0e68 (b0 = casing frame, 99 = never). */
typedef struct
{
    uint8_t endFrame;
    uint8_t fireFrame;
    uint8_t ammoFrame;
    uint8_t casingFrame;
    int16_t muzzle[3];
} SrGunInfo;

static const SrGunInfo kGun[3] = {
    { 0x08, 5, 1, 3,  { 110, 540, 0 } },  /* Beretta */
    { 0x18, 5, 1, 25, { 640, 1110, 0 } }, /* shotgun */
    { 0x0C, 5, 1, 99, { 160, 610, 0 } },  /* Python */
};

/* Up/down aim tilt when no target is in front (Duke horiz 164/36 vs 100). */
#define SR_AIM_TILT        Q12_ANGLE(20.0f)
#define SR_SHOT_CONE       0x100 /* host adaptation: soft aim cone for an unlocked shot */
#define SR_RELOAD_HANDGUN  0x11 /* fire_beretta_fx: fire_consume_ammo_stack frame */
#define SR_RELOAD_PYTHON   0x1C /* fire_weapon_fx ITEM_COLT_PYTHON_MAG 0x00459090 */
#define SR_PITCH_MIN       Q12_ANGLE(33.75f) /* Player_CombatUpdate's clamp */
#define SR_PITCH_MAX       Q12_ANGLE(146.25f)

static const SrGunInfo* SrGun_Info(int w)
{
    if (w < SR_WPN_BERETTA || w > SR_WPN_PYTHON)
        return &kGun[0];
    return &kGun[w - SR_WPN_BERETTA];
}

static int SrGun_Dir(int aimflags)
{
    /* the decomp ADDs the down bit (0x00457bc1); Ghidra's SUB form is wrong */
    return ((aimflags & 0x20) >> 4) + ((aimflags & 0xFF) >> 7);
}

void SrGun_DropLock(void)
{
    g_SrPlayer.aimLock   = 0;
    g_SrPlayer.aimTarget = -1;
}

static int SrGun_TargetValid(int idx)
{
    return SrCtl_NpcIsLiveEnemy(idx) && SrCtl_NpcDistRe(idx) <= g_SrAimRangeRe && SrCtl_NpcVisible(idx);
}

/* player_reticle_enemy 0x00496910: nearest visible enemy anywhere around
 * (turn_toward_target(.., 0x800) accepts the whole circle). For guns the last
 * write wins: an enemy at/above Jill's floor (decomp y < 1) beats one below. */
int SrGun_Acquire(void)
{
    const s_SubCharacter* pl = &g_SysWork.playerWork.player;
    int     nearestIdx = -1, lowIdx = -1, standingIdx = -1;
    int32_t nearestD = 0x7FFFFFFF, lowD = 0x7FFFFFFF, standingD = 0x7FFFFFFF;
    int     i;

    SrGun_DropLock();
    for (i = 0; i < SrCtl_NpcCount(); i++)
    {
        int32_t d;

        if (!SrCtl_NpcIsLiveEnemy(i))
            continue;
        d = SrCtl_NpcDistRe(i);
        if (d > g_SrAimRangeRe || !SrCtl_NpcVisible(i))
            continue;
        if (d < nearestD)
        {
            nearestIdx = i;
            nearestD   = d;
        }
        if (g_SysWork.npcs[i].position.vy <= pl->position.vy + Q12(0.25f))
        {
            if (d < lowD)
            {
                lowIdx = i;
                lowD   = d;
            }
        }
        else if (d < standingD)
        {
            standingIdx = i;
            standingD   = d;
        }
    }

    if (nearestIdx < 0)
        return 0;
    g_SrPlayer.aimTarget = (int16_t)(lowIdx >= 0 ? lowIdx : standingIdx >= 0 ? standingIdx : nearestIdx);
    g_SrPlayer.aimLock   = 1;
    if (g_SrCfgDebug)
        SH_DBG("[SR] aim lock npc %d (chara %d) at %d RE units", g_SrPlayer.aimTarget,
               (int)g_SysWork.npcs[g_SrPlayer.aimTarget].model.charaId, SrCtl_NpcDistRe(g_SrPlayer.aimTarget));
    return 1;
}

/* entity_rotate_toward_target with Jill's steps (0x004578f0 tail):
 * ((id&1)+6)*0x20 = 0xe0 inside the 0x200 cone, (id&1)*0x20+0xf0 = 0x110 outside. */
static void SrGun_Follow(void)
{
    int idx = g_SrPlayer.aimTarget;
    int delta, step;

    if (!SrGun_TargetValid(idx))
    {
        SrGun_DropLock();
        return;
    }
    delta = SrCtl_AngleDelta(g_SrPlayer.angle, SrCtl_NpcYawRe(idx));
    step  = (delta > -0x200 && delta < 0x200) ? 0xE0 : 0x110;
    if (delta > step)
        delta = step;
    if (delta < -step)
        delta = -step;
    SrCtl_Rotate(delta);
}

/* Host adaptation of apply_weapon_damage's aim: SH's hitscan needs a yaw and
 * a pitch; RE1 resolved hits against the reticle target. */
static void SrGun_Fire(int w)
{
    const SrGunInfo*      gi = SrGun_Info(w);
    const s_SubCharacter* pl = &g_SysWork.playerWork.player;
    SrPlayer*             p  = &g_SrPlayer;
    int    tgt = -1;
    int    yaw = Sr_ShYawFromRe(p->angle);
    int    pitch = Q12_ANGLE(90.0f);
    int    i;

    SrAudio_Play(w == SR_WPN_SHOTGUN ? SR_SFX_SHOTGUN : SR_SFX_HANDGUN);

    if (p->aimTarget >= 0 && SrGun_TargetValid(p->aimTarget))
    {
        tgt = p->aimTarget;
    }
    else
    {
        int32_t best = 0x7FFFFFFF;

        for (i = 0; i < SrCtl_NpcCount(); i++)
        {
            int32_t d;
            int     da;

            if (!SrCtl_NpcIsLiveEnemy(i))
                continue;
            d = SrCtl_NpcDistRe(i);
            if (d > g_SrAimRangeRe || d >= best)
                continue;
            da = SrCtl_AngleDelta(p->angle, SrCtl_NpcYawRe(i));
            if (da < -SR_SHOT_CONE || da > SR_SHOT_CONE)
                continue;
            if (!SrCtl_NpcVisible(i))
                continue;
            best = d;
            tgt  = i;
        }
    }

    if (tgt >= 0)
        yaw = Sr_ShYawFromRe(SrCtl_NpcYawRe(tgt));

    if (p->aimflags & 0x80)
    {
        pitch = Q12_ANGLE(90.0f) + SR_AIM_TILT;
    }
    else if (p->aimflags & 0x20)
    {
        pitch = Q12_ANGLE(90.0f) - SR_AIM_TILT;
    }
    else if (tgt >= 0)
    {
        const s_SubCharacter* npc = &g_SysWork.npcs[tgt];
        int32_t muzzleY = pl->position.vy - Sr_ReToQ12(1400); /* chest-high hand, +Y down */
        int32_t midY    = npc->position.vy + ((npc->collision.box.top + npc->collision.box.height) / 2);
        int32_t dist    = Sr_ReToQ12(SrCtl_NpcDistRe(tgt));

        if (dist < Q12(0.1f))
            dist = Q12(0.1f);
        /* >90 aims up; SH +Y is down so a higher target has the smaller y */
        pitch = Q12_ANGLE(90.0f) + ratan2(muzzleY - midY, dist);
    }
    if (pitch < SR_PITCH_MIN)
        pitch = SR_PITCH_MIN;
    if (pitch > SR_PITCH_MAX)
        pitch = SR_PITCH_MAX;

    p->shotPending = 1;
    p->shotWeapon  = (uint8_t)w;
    p->shotYaw     = (int16_t)(yaw & 0xFFF);
    p->shotPitch   = (int16_t)pitch;
    (void)gi;

    if (g_SrCfgDebug)
        SH_DBG("[SR] fire wpn %d qty %d tgt %d yaw 0x%03X pitch 0x%03X", w, SrItems_EquippedQty(), tgt,
               p->shotYaw, p->shotPitch);
}

/* ---- behaviours -------------------------------------------------------- */

/* player_behavior_12_gun_aim 0x004578f0 */
static void SrGun_Raise(void)
{
    SrPlayer* p   = &g_SrPlayer;
    uint16_t  pad = g_SrPad.pad;

    if (p->phase == 0)
    {
        SrCtl_NewMotion(5);
        p->phase    = 1;
        p->aimflags = 0;
        SrCtl_SetSpeedCur(1);
        SrGun_Acquire();
    }
    else if (p->phase == 2)
    {
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
        return;
    }

    /* a fresh fire press drops the initial reticle lock (weaponAimState = 0) */
    if (g_SrPad.pressed & SR_PAD_FIRE)
        SrGun_DropLock();

    p->phase += (uint8_t)SrCtl_JointMove(0, 0, 0x400);

    /* Jill: 0x48 - 0x10 */
    if (pad & SR_PAD_RIGHT)
        SrCtl_Rotate(0x38);
    if (pad & SR_PAD_LEFT)
        SrCtl_Rotate(-0x38);

    /* quick aim once the raise has passed frame 9 (Jill) */
    if (g_SrJillAnim.frame > 9)
    {
        if (pad & SR_PAD_BACK)
        {
            p->aimflags = 0x20;
            p->behavior = SR_BHV_GUN_DIR;
            p->phase    = 0;
            g_SrJillAnim.motion = 11;
            return;
        }
        if (pad & SR_PAD_FWD)
        {
            p->aimflags = 0x80;
            p->behavior = SR_BHV_GUN_DIR;
            p->phase    = 0;
            g_SrJillAnim.motion = 8;
            return;
        }
    }
}

/* player_behavior_13_gun_raise 0x00457b80 (pose) + _hold_input 0x00457de0 */
static void SrGun_Hold(int w)
{
    SrPlayer* p   = &g_SrPlayer;
    SrAnim*   a   = &g_SrJillAnim;
    uint16_t  pad = g_SrPad.pad;
    int       olddir = SrGun_Dir(p->aimflags);
    uint8_t   old;
    int       d;

    switch (p->phase)
    {
        case 0:
            SrCtl_NewMotion(olddir * 3 + 7);
            p->phase = 1;
            SrCtl_SetSpeedCur(0);
            /* fall through */
        case 1:
            SrCtl_JointMove(0, 0, 0x400);
            break;

        case 2:
            if (a->blend == 0)
            {
                /* body-bank turning pose: visibleWeapon*3 + 2 + dir */
                p->phase = 3;
                SrCtl_NewMotion(SrJill_VisibleWeapon() * 3 + 2 + olddir);
                a->blend = 7;
                SrCtl_SetSpeedCur(1);
            }
            else
            {
                SrCtl_JointMove(0, 0, 0x200);
            }
            break;

        case 3:
            if (a->blend != 0)
            {
                SrCtl_JointMove(1, 0, 0x200);
            }
            else
            {
                p->phase = 2;
                SrCtl_NewMotion(olddir * 3 + 7);
                a->blend = 7;
                SrCtl_SetSpeedCur(1);
            }
            break;

        default:
            break;
    }

    /* ---- input ---- */
    old         = p->aimflags;
    p->aimflags = (uint8_t)((p->aimflags & 0x1F) | 0x40);
    if (pad & SR_PAD_AIMUP)
        p->aimflags = (uint8_t)((p->aimflags & 0x1F) | 0x80);
    if (pad & SR_PAD_AIMDOWN)
        p->aimflags = (uint8_t)((p->aimflags & 0x1F) | 0x20);
    d = SrGun_Dir(p->aimflags);

    if ((p->aimflags ^ old) & 0xA0)
    {
        p->behavior = SR_BHV_GUN_DIR;
        p->phase    = 0;
        a->motion   = (uint8_t)(d * 3 + 5);
    }
    if ((old & 0x40) && (p->aimflags & 0xA0))
    {
        p->behavior = SR_BHV_GUN_DIR;
        p->phase    = 0;
        a->motion   = (uint8_t)(d * 3 + 5);
    }
    if ((old & 0xA0) && (p->aimflags & 0x40))
    {
        /* release to neutral plays the old transition reversed (LEA down + up*2) */
        p->behavior = SR_BHV_GUN_DIRREV;
        p->phase    = 0;
        a->motion   = (uint8_t)((((old >> 7) & 1) + ((old >> 5) & 1) * 2) * 3 + 5);
    }

    if (!(pad & SR_PAD_AIM))
    {
        p->behavior = SR_BHV_GUN_LOWER;
        p->phase    = 0;
        return;
    }

    if (pad & SR_PAD_FIRE)
    {
        if (SrItems_EquippedQty() > 0)
        {
            p->behavior = SR_BHV_GUN_FIRE;
            p->phase    = 0;
            return;
        }
        if (g_SrPad.pressed & SR_PAD_FIRE)
        {
            /* Play3DSnd(1, 9): the empty click */
            SrAudio_Play(SR_SFX_DRY_FIRE);
            if (SrItems_HasAmmoFor(w))
            {
                p->behavior = SR_BHV_GUN_RELOAD;
                p->phase    = 0;
                return;
            }
        }
    }

    if (pad & SR_PAD_RIGHT)
    {
        SrCtl_Rotate(0x38);
        if (p->phase < 2)
        {
            p->phase = 2;
            a->blend = 0;
        }
        return;
    }
    if (pad & SR_PAD_LEFT)
    {
        SrCtl_Rotate(-0x38);
        if (p->phase < 2)
        {
            p->phase = 2;
            a->blend = 0;
        }
        return;
    }
    if (p->phase > 1)
        p->phase = 0;
}

/* player_behavior_14_autoaim 0x00458090/0x004580f0: fire. Frame checks use the
 * frame index AFTER Joint_move, exactly as the decomp. */
static void SrGun_FireStep(int w)
{
    const SrGunInfo* gi  = SrGun_Info(w);
    SrPlayer*        p   = &g_SrPlayer;
    SrAnim*          a   = &g_SrJillAnim;
    uint16_t         pad = g_SrPad.pad;
    int              shotgun = (w == SR_WPN_SHOTGUN);
    uint8_t          f;

    if (p->phase == 2)
    {
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
        if (SrItems_EquippedQty() == 0)
            SrAudio_Play(SR_SFX_DRY_FIRE);
        return;
    }
    if (p->phase == 0)
    {
        /* autoaim_raise: frame 0, blend 3, motion (dir+2)*3; timing left as is */
        p->phase  = 1;
        a->frame  = 0;
        a->blend  = 3;
        a->motion = (uint8_t)((SrGun_Dir(p->aimflags) + 2) * 3);
        SrCtl_SetSpeedCur(1);
    }

    p->phase += (uint8_t)SrCtl_JointMove(0, 0, 0x400);
    f = a->frame;

    if (f == gi->ammoFrame)
        SrItems_EquippedQtyDec();

    if (f == gi->fireFrame)
        SrGun_Fire(w);

    if (f == gi->casingFrame && g_SrCfgDebug)
        SH_DBG("[SR] casing (wpn %d frame %d)", w, f);

    /* The decomp applies the shotgun's damage again on frames 7 and 9. SH's own
     * shotgun attack already carries the whole pellet spread, so a second and
     * third SH dispatch would triple "normal" damage: logged only. */
    if (shotgun && (f == 7 || f == 9) && g_SrCfgDebug)
        SH_DBG("[SR] shotgun follow-up frame %d (no extra SH dispatch)", f);

    if (f > gi->endFrame && !(pad & SR_PAD_AIM))
    {
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
    }

    if (shotgun && (uint8_t)(gi->endFrame - f) == 2)
        SrAudio_Play(SR_SFX_PUMP);

    if (shotgun && f > gi->endFrame &&
        (((p->aimflags & 0xA0) && !(pad & (SR_PAD_FWD | SR_PAD_BACK))) ||
         ((p->aimflags & 0x80) && !(pad & SR_PAD_FWD)) ||
         ((p->aimflags & 0x20) && !(pad & SR_PAD_BACK))))
    {
        p->aimflags = (uint8_t)((p->aimflags & 0x1F) | 0x40);
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
    }
}

/* player_behavior_15_gun_fire (0x15 forward, 0x16 reversed): aim-direction
 * transition, animation only. The motion was preset by the caller. */
static void SrGun_DirStep(void)
{
    SrPlayer* p = &g_SrPlayer;
    SrAnim*   a = &g_SrJillAnim;

    if (p->phase == 2)
    {
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
        return;
    }
    if (p->phase == 0)
    {
        SrCtl_SetSpeedCur(1);
        p->phase = 1;
        a->frame = 0;
        a->blend = 3;
    }

    p->phase += (uint8_t)SrCtl_JointMove(0, p->behavior == SR_BHV_GUN_DIRREV, 0x400);

    if (g_SrPad.pad & (SR_PAD_FWD | SR_PAD_BACK))
    {
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
    }
}

/* player_behavior_17_holster 0x00458e10: raise motion 5 played reversed */
static void SrGun_Lower(void)
{
    SrPlayer* p   = &g_SrPlayer;
    SrAnim*   a   = &g_SrJillAnim;
    uint16_t  pad = g_SrPad.pad;

    if (pad & SR_PAD_RIGHT)
        SrCtl_Rotate(0x50);
    if (pad & SR_PAD_LEFT)
        SrCtl_Rotate(-0x50);

    if (p->phase == 0)
    {
        a->motion = 5;
        a->blend  = 3;
        SrCtl_SetSpeedCur(1);
        p->phase = 1;
    }

    if (SrCtl_JointMove(0, 1, 0x400))
    {
        p->behavior = SR_BHV_IDLE;
        p->phase    = 0;
    }
}

/* player_behavior_18_hold_fire 0x00458ec0 + fire_weapon_fx: reload. Frame
 * checks read the frame BEFORE Joint_move. */
static void SrGun_Reload(int w)
{
    SrPlayer* p = &g_SrPlayer;
    SrAnim*   a = &g_SrJillAnim;

    if (p->phase == 0)
    {
        SrCtl_NewMotion(14);
        p->phase = 1;
        return;
    }

    if (a->timing <= 1)
    {
        if (w == SR_WPN_SHOTGUN)
        {
            if (a->frame == 0x0F || a->frame == 0x19 || a->frame == 0x23)
            {
                if (a->frame == 0x0F)
                    SrItems_ReloadEquipped();
                SrAudio_Play(SR_SFX_SHELL_RELOAD);
            }
        }
        else if (w == SR_WPN_PYTHON)
        {
            /* The cylinder fills 11 frames after the Beretta's magazine, so a
             * hit in between cancels it empty. Play3DSnd(1, 9, 0xa) is bank 1
             * slot 9 of the magnum bank: the same wav as the dry click. The
             * frame-0xc ejected-case billboard has no SR renderer yet. */
            if (a->frame == SR_RELOAD_PYTHON)
            {
                SrItems_ReloadEquipped();
                SrAudio_Play(SR_SFX_DRY_FIRE);
            }
        }
        else if (a->frame == SR_RELOAD_HANDGUN)
        {
            /* fire_consume_ammo_stack 0x0045a580 */
            SrItems_ReloadEquipped();
            SrAudio_Play(SR_SFX_MAGAZINE);
        }
    }

    if (SrCtl_JointMove(0, 0, 0x400))
    {
        p->behavior = SR_BHV_GUN_HOLD;
        p->phase    = 0;
    }
}

void SrGun_Tick(void)
{
    SrPlayer* p   = &g_SrPlayer;
    uint16_t  pad = g_SrPad.pad;
    int       w   = SrItems_EquippedReWeapon();

    if (!SrCtl_IsGunWeapon(w))
    {
        p->behavior = SR_BHV_IDLE;
        p->phase    = 0;
        SrGun_DropLock();
        return;
    }

    /* Held aim keeps tracking; a shot, a manual turn or a fresh fire press
     * releases the lock (Duke re_gun_step / upstream GunStep). */
    if ((pad & SR_PAD_AIM) && !(pad & (SR_PAD_RIGHT | SR_PAD_LEFT)) &&
        p->behavior != SR_BHV_GUN_FIRE && !(g_SrPad.pressed & SR_PAD_FIRE))
    {
        if (p->aimLock)
            SrGun_Follow();
    }
    else
    {
        SrGun_DropLock();
    }

    switch (p->behavior)
    {
        case SR_BHV_GUN_RAISE:
            SrGun_Raise();
            break;
        case SR_BHV_GUN_HOLD:
            SrGun_Hold(w);
            break;
        case SR_BHV_GUN_FIRE:
            SrGun_FireStep(w);
            break;
        case SR_BHV_GUN_DIR:
        case SR_BHV_GUN_DIRREV:
            SrGun_DirStep();
            break;
        case SR_BHV_GUN_LOWER:
            SrGun_Lower();
            break;
        case SR_BHV_GUN_RELOAD:
            SrGun_Reload(w);
            break;
        default:
            p->behavior = SR_BHV_IDLE;
            p->phase    = 0;
            break;
    }
}

/* ---- hook H10: shot dispatch ------------------------------------------- */

static int SrGun_ShAttack(int w)
{
    switch (w)
    {
        case SR_WPN_SHOTGUN:
            return WEAPON_ATTACK(EquippedWeaponId_Shotgun, AttackInputType_Tap);
        case SR_WPN_PYTHON:
            return WEAPON_ATTACK(EquippedWeaponId_HuntingRifle, AttackInputType_Tap);
        default:
            return WEAPON_ATTACK(EquippedWeaponId_Handgun, AttackInputType_Tap);
    }
}

/* SH's own kick on a downed enemy: func_8008B714 gives Kick against a target
 * with CharaFlag_Unk2 its finisher damage (bodyprog_combat_8008A058.c:1558).
 * The hit point is the target itself, since Harry's foot bone stays in idle. */
static void SrGun_DispatchKick(struct _SubCharacter* player, s_PlayerExtra* extra)
{
    SrPlayer*             p = &g_SrPlayer;
    const s_SubCharacter* n;
    VECTOR3               pos;
    s32                   weaponAttack = WEAPON_ATTACK(EquippedWeaponId_Kick, AttackInputType_Tap);
    s8                    savedAttack  = g_SysWork.playerCombat.weaponAttack;
    s16                   savedField0  = player->field_44.field_0;
    s32                   savedStatus  = extra->model.anim.status;
    s32                   ret;

    if (p->deathStage != 0 || p->kickNpc < 0 || p->kickNpc >= NPC_COUNT_MAX)
        return;
    n = &g_SysWork.npcs[p->kickNpc];
    if (n->model.charaId == Chara_None || n->health <= 0)
        return;
    pos.vx = n->position.vx + n->collision.shapeOffsets.box.vx;
    pos.vy = n->position.vy;
    pos.vz = n->position.vz + n->collision.shapeOffsets.box.vz;

    g_SysWork.playerCombat.weaponAttack   = (s8)weaponAttack;
    g_SysWork.playerCombat.attackPosition = pos;
    player->field_44.field_0              = 1;
    extra->model.anim.status |= 1;

    ret = func_8008A0E4(1, weaponAttack, player, &pos, &g_SysWork.npcs[0],
                        ratan2(pos.vx - player->position.vx, pos.vz - player->position.vz), Q12_ANGLE(90.0f));

    extra->model.anim.status            = savedStatus;
    player->field_44.field_0            = savedField0;
    g_SysWork.playerCombat.weaponAttack = savedAttack;
    SrAudio_Play(SR_SFX_BODY_THUD);
    if (g_SrCfgDebug)
        SH_DBG("[SR] kick npc %d -> %s (%d)", p->kickNpc, ret == NO_VALUE ? "no hit" : "hit", ret);
}

/* Replaces Player_CombatUpdate (game_sys_states.c:378-389). Runs after the
 * draw, where SH dispatches its own hits, so the muzzle comes from the pose
 * that was just drawn. */
void Sr_CombatUpdate(struct _SubCharacter* player)
{
    SrPlayer*        p = &g_SrPlayer;
    const SrGunInfo* gi;
    s_PlayerExtra*   extra = &g_SysWork.playerWork.extra;
    int32_t          muzzle[3];
    VECTOR3          pos;
    s32              weaponAttack;
    s8               savedAttack;
    s16              savedField0;
    s32              savedStatus;
    s32              ret;

    if (!Sr_Active() || player == NULL)
        return;
    if (p->kickPending)
    {
        p->kickPending = 0;
        SrGun_DispatchKick(player, extra);
    }
    if (!p->shotPending)
        return;
    p->shotPending = 0;
    if (p->deathStage != 0)
        return;

    gi = SrGun_Info(p->shotWeapon);
    SrJill_JointWorldPos(14, gi->muzzle, muzzle);
    if (muzzle[0] == 0 && muzzle[1] == 0 && muzzle[2] == 0)
    {
        /* Jill's rig not built yet: Harry's hidden right hand is posed at the
         * same spot (Player_CombatUpdate's own source). */
        muzzle[0] = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightHand].workm.t[0]);
        muzzle[1] = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightHand].workm.t[1]);
        muzzle[2] = Q8_TO_Q12(g_SysWork.playerBoneCoords[HarryBone_RightHand].workm.t[2]);
    }
    pos.vx = muzzle[0];
    pos.vy = muzzle[1];
    pos.vz = muzzle[2];

    weaponAttack = SrGun_ShAttack(p->shotWeapon);

    savedAttack = g_SysWork.playerCombat.weaponAttack;
    savedField0 = player->field_44.field_0;
    savedStatus = extra->model.anim.status;

    g_SysWork.playerCombat.weaponAttack   = (s8)weaponAttack;
    g_SysWork.playerCombat.attackPosition = pos;
    player->field_44.field_0              = 1;
    /* func_8008A0E4 drops the shot unless the upper-body anim is active (odd
     * status), bodyprog_combat_8008A058.c ~:229 */
    extra->model.anim.status |= 1;

    ret = func_8008A0E4(1, weaponAttack, player, &pos, &g_SysWork.npcs[0], p->shotYaw, p->shotPitch);
    SrZombie_AfterShot(p->shotWeapon, p->aimflags != 0 ? p->aimflags : 0x40);

    extra->model.anim.status             = savedStatus;
    player->field_44.field_0             = savedField0;
    g_SysWork.playerCombat.weaponAttack  = savedAttack;
    /* enemies hear the shot (Pc_FreeAimGunUpperBody sets the same value) */
    player->properties.player.field_10C = 0xC8;

    if (g_SrCfgDebug)
        SH_DBG("[SR] shot wpn %d attack %d muzzle %.2f %.2f %.2f -> %s (%d)", p->shotWeapon, weaponAttack,
               pos.vx / 4096.0, pos.vy / 4096.0, pos.vz / 4096.0, ret == NO_VALUE ? "no hit" : "hit", ret);
}
