/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SR_CONTROL_INTERNAL_H
#define SR_CONTROL_INTERNAL_H

/* Private glue between the control module's files (sr_core, sr_pad,
 * sr_control, sr_gun, sr_health). Nothing outside control includes this.
 * Self-contained like sr.h: SH types only as forward declarations, so it can
 * be included before or after game.h. */

#include "sr.h"

struct _SubCharacter;
struct _PlayerExtra;

/* sr_core.c */
extern int g_SrAssetsOk;

/* sr_pad.c: run modifier state for the extraWalkRunCtrl inversion (latched
 * per frame like the rest of the pad). */
int SrPad_RunInverted(void);
uint16_t SrPad_Remap(uint16_t raw); /* pure kPadRemap0 step (host-testable) */

/* sr_control.c */
#define SR_ENEMY_RANGE_RE 8000 /* checkAngularViewAndDistance(0x200, 8000) and the gun auto-target default */

extern int g_SrAimRangeRe; /* auto-target range (RE units), console-tunable */

void SrCtl_Rotate(int inc);
/* Decomp Add_speedXZ(dir): commit this tick's translation from move_speed_current. */
void SrCtl_AddSpeed(int dirOffset);
void SrCtl_SetSpeedCur(int s);
int  SrCtl_SpeedCur(void);
int  SrCtl_IsGunWeapon(int reWeaponId);
/* JointMove on the BODY bank (body=1) or the visible weapon bank. */
int  SrCtl_JointMove(int body, int reverse, int step);
void SrCtl_NewMotion(int motion);
/* Shortest signed RE delta from a to b, in [-0x800, 0x7FF]. */
int  SrCtl_AngleDelta(int a, int b);

/* Enemy queries over g_SysWork.npcs[] (filter = Pc_AimAssistFind's). */
int     SrCtl_NpcIsLiveEnemy(int idx);
int32_t SrCtl_NpcDistRe(int idx);          /* horizontal, RE units */
int     SrCtl_NpcYawRe(int idx);           /* RE yaw from Jill toward the npc */
int     SrCtl_NpcVisible(int idx);         /* SH world ray, no characters */
int     SrCtl_NpcCount(void);
/* checkAngularViewAndDistance(halfAngle, maxDist) over every live enemy. */
int     SrCtl_EnemyInView(int halfAngle, int32_t maxDistRe);

/* sr_gun.c */
void SrGun_Tick(void);          /* behaviours 0x12..0x18 */
void SrGun_DropLock(void);
int  SrGun_Acquire(void);       /* player_reticle_enemy: 1 if a target was locked */

/* sr_health.c */
void SrHealth_DeathTick(void);  /* deathStage 1..2, one RE tick */
void SrHealth_Kill(struct _SubCharacter* player, struct _PlayerExtra* extra); /* hp reached 0 */
void SrHealth_SyncFromSh(struct _SubCharacter* player); /* adopt SH health changed behind SR's back */
void SrHealth_ResetMirror(void);

/* Per-frame SH-side flag: set by sr_core when the gameplay tick loop ran (so
 * Sr_PlayerTick knows a script/sysState did not own the frame). */
extern uint32_t g_SrGameplayFrameTag;

#endif /* SR_CONTROL_INTERNAL_H */
