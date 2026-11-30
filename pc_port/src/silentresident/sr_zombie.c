/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident, module enemy: RE1 zombies (EM1100/EM1101/EM1111) in SH rooms.
 *
 * A zombie is an RE state machine ported from the decomp's Zombie.cpp (Z, see
 * work/recon_zombie.md for every table and line reference) that owns one
 * g_SysWork.npcs[] slot under Chara_Chicken, an id no map loads. With no anim
 * slot for that id SH neither runs AI on it nor draws it, but everything that
 * lists npcs[] sees it: SR's auto-target and SH's bullet ray hit it, Jill and
 * the SH monsters collide with it, and the radio hears it. SR ticks it at 30 Hz
 * with Jill, moves it through SH collision once per frame (func_8005CB20, the
 * NPC mover with wall slide) and draws it through Jill's lit rig chain.
 *
 * Simplified against RE1 for v1: no SCD-scripted or eating spawn types, no
 * vomit, no gore physics, the waypoint is the player once seen (RE refreshes it
 * through room zones), and sight is capped at SR_Z_SIGHT_RE because SH rooms
 * are far larger than RE's. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/math/math.h"
#include "bodyprog/chara/chara.h"
#include "bodyprog/collision/collision.h"
#include "bodyprog/collision/ray.h"
#include "bodyprog/map/map.h"
#include "bodyprog/savegame.h"
#include "sh_log.h"

#include "sr.h"
#include "sr_control_internal.h"
#include "sr_jill_internal.h"

#define SR_Z_MAX        8
#define SR_Z_CHARA      Chara_Chicken
#define SR_Z_VARIANTS   3
#define SR_Z_SLOT_BASE  305
#define SR_Z_ROOMS      256
#define SR_Z_SIGHT_RE   19680 /* 12 m */
#define SR_Z_SPAWN_NEAR Q12(4.0f)

enum
{
    ZS_ACT   = 1, /* zombie_state_check: chase-type behaviours */
    ZS_HIT   = 2, /* zombie_damaged */
    ZS_DIE   = 3, /* zombie_die + zombie_dead_animation */
    ZS_DEAD  = 4, /* corpse */
    ZS_GRAB  = 5  /* zombie_attack */
};

enum
{
    ZA_IDLE  = 0,
    ZA_SHAMB = 1,
    ZA_CHASE = 2,
    ZA_SPIN  = 3,
    ZA_FALL  = 7,
    ZA_EAT   = 8,
    ZA_WAIT  = 9,  /* another zombie owns the grab: stand */
    ZA_CRAWL = 10
};

typedef struct SrZombieTag
{
    uint8_t live, variant, home;
    uint8_t slot;
    uint8_t state, action, sub;
    uint8_t prone;        /* behaviour LAYING: crawler */
    uint8_t aware;        /* waypoint acquired */
    uint8_t knock;        /* action_speed 0x80: knock-down pending */
    uint8_t stagger;      /* handgun hits left before a knock-down */
    uint8_t immune;       /* hit_state != 0 */
    uint8_t react;        /* hit reaction kind */
    uint8_t dieKind;
    uint8_t headless;
    uint8_t grabDir;
    uint8_t losCnt;
    int16_t health;
    int16_t angle;        /* RE yaw */
    int16_t speed;        /* RE units this tick along angle + dir */
    int16_t dir;
    int16_t timer;
    int16_t timer2;
    int16_t weaveIn, weaveLeft;
    int16_t moanCd;
    int16_t biteTick;
    int16_t stuckTicks;
    int16_t grabCd;       /* ticks before this zombie may grab again */
    int8_t  spinDir;      /* wall steering: -1/1 while turning off an obstacle */
    uint8_t spinOk;       /* free-moving ticks while steering */
    int16_t kickedBack;   /* ticks of slide away after being kicked off a leg */
    int32_t accX, accZ;   /* Q12 translation owed to collision this frame */
    int32_t grabX, grabZ; /* Q12 grab point */
    uint32_t pathTick;
    SrAnim  anim;
} SrZombie;

typedef struct
{
    int        loaded, ok;
    SrEmd      emd;
    SrDrawMesh body[SR_JOINTS];
    SrSkin     skin;
    int        builtPct;
} SrZombieModel;

static const char* const s_zFile[SR_Z_VARIANTS] = { "Enemy/EM1100.EMD", "Enemy/EM1101.EMD", "Enemy/EM1111.EMD" };
static const char* const s_zName[SR_Z_VARIANTS] = { "EM1100", "EM1101", "EM1111" };

int g_SrCfgZombies = 3;
int g_SrCfgDemo    = 1;

static SrZombieModel s_model[SR_Z_VARIANTS];
static SrZombie      s_z[SR_Z_MAX];
static int           s_ready;
static int           s_grabber = -1;   /* zombie index holding Jill */
static SrZombie*     s_lastSpawned;
static int16_t       s_jillAttackTimer; /* player attackTimer: a regrab within 150 ticks is short */
static uint8_t       s_jillPhase;
static uint8_t       s_jillAnimIdx;
static uint32_t      s_rng = 0x5EED1234u;

static int8_t  s_roomAlive[SR_Z_ROOMS]; /* -1 = not yet visited */
static uint8_t s_roomPresent[SR_Z_ROOMS];
static uint8_t s_roomSave[SR_Z_ROOMS];
static int     s_mapIdx = -1;
static int     s_spawnRetry;

/* RE1 tables (Z:88, Z:111, Z:616, Z:1440-1470). */
static const uint8_t s_healthTbl[16]  = { 59, 59, 79, 59, 59, 39, 59, 79, 79, 99, 59, 79, 59, 59, 79, 59 };
static const uint8_t s_staggerTbl[32] = { 3, 4, 5, 3, 4, 3, 5, 4, 3, 4, 5, 3, 4, 3, 5, 4,
                                          3, 4, 5, 3, 4, 3, 5, 4, 3, 4, 5, 3, 4, 3, 5, 4 };
static const uint8_t s_lieTbl[16]     = { 2, 4, 4, 4, 4, 4, 4, 6, 6, 6, 6, 6, 6, 9, 9, 9 };
static const uint8_t s_reactTbl[14]   = { 0, 0, 5, 0, 2, 0, 0, 4, 4, 0, 0, 0, 0, 0 };
static const uint8_t s_grabAnim[4]    = { 17, 20, 23, 26 };
static const uint8_t s_grabJill[4]    = { 0, 3, 6, 9 };
/* The leg grab from behind ends in motion 11, Jill stamping the crawler off.
 * The front one (8) turns her half round and only looks right in the grab. */
#define SR_Z_KICK_MOTION 11

extern u8 g_PcNpcDebugSpawned[NPC_COUNT_MAX];

static int  s_lastWeapon;
static int  s_lastAim;
static void z_on_shot(SrZombie* z, int reWeapon, int aimflags);

static int z_rand(void)
{
    s_rng = s_rng * 1103515245u + 12345u;
    return (int)((s_rng >> 16) & 0x7FFF);
}

/* ---- sounds ------------------------------------------------------------ */

static void z_sound(const SrZombie* z, SrSfx id)
{
    const s_SubCharacter* p   = &g_SysWork.playerWork.player;
    const s_SubCharacter* npc = &g_SysWork.npcs[z->slot];
    int32_t               d   = abs(npc->position.vx - p->position.vx) + abs(npc->position.vz - p->position.vz);
    float                 g   = 1.0f - (float)d / (float)Q12(16.0f);

    if (g > 0.05f)
        SrAudio_PlayGain(id, g);
}

static void z_moan(SrZombie* z)
{
    if (z->moanCd <= 0)
    {
        z_sound(z, SR_SFX_Z_MOAN_HIT);
        z->moanCd = 150;
    }
}

/* ---- data ------------------------------------------------------------- */

static int z_model_load(int v)
{
    SrZombieModel* m = &s_model[v];
    int            j, tris = 0;

    if (m->loaded)
        return m->ok;
    m->loaded     = 1;
    m->skin.slot  = SR_Z_SLOT_BASE + v;
    m->skin.name  = s_zName[v];
    if (!SrData_Exists(s_zFile[v]) || !SrData_LoadEmd(s_zFile[v], &m->emd))
    {
        SH_DBG("[SR] zombie %s missing; variant off", s_zName[v]);
        return 0;
    }
    if (m->emd.damage.emr == NULL || m->emd.body.emr == NULL || m->emd.meshCount < SR_JOINTS)
    {
        SH_DBG("[SR] zombie %s lacks banks/meshes (body %p damage %p meshes %d)", s_zName[v],
               (void*)m->emd.body.emr, (void*)m->emd.damage.emr, m->emd.meshCount);
        SrData_FreeEmd(&m->emd);
        return 0;
    }
    for (j = 0; j < SR_JOINTS; j++)
    {
        SrRig_MeshBuild(&m->emd.mesh[j], &m->body[j], m->skin.slot);
        tris += m->body[j].nTri;
    }
    m->builtPct = g_SrCfgScalePct;
    if (tris == 0 || !SrSkin_Decode(&m->skin, &m->emd))
    {
        SH_DBG("[SR] zombie %s unusable (tris %d)", s_zName[v], tris);
        return 0;
    }
    m->ok = 1;
    SH_DBG("[SR] zombie %s ready: %d tris, %d body motions, %d damage motions", s_zName[v], tris,
           m->emd.body.motionCount, m->emd.damage.motionCount);
    return 1;
}

int SrZombie_Init(void)
{
    int v, n = 0;

    for (v = 0; v < SR_Z_VARIANTS; v++)
        n += z_model_load(v);
    s_ready = s_model[0].ok;
    SH_DBG("[SR] zombies: %d of %d variants, %s (sr_zombies=%d per room)", n, SR_Z_VARIANTS,
           s_ready ? "on" : "off (EM1100 missing)", g_SrCfgZombies);
    return s_ready;
}

static const SrZombieModel* z_mdl(const SrZombie* z)
{
    return &s_model[s_model[z->variant].ok ? z->variant : 0];
}

static void z_new_motion(SrZombie* z, int motion)
{
    SrAnim_NewMotion(&z->anim, motion);
}

static int z_move(SrZombie* z, int reverse)
{
    const SrBank* b = &z_mdl(z)->emd.body;

    if (z->anim.motion >= b->motionCount)
        return 1;
    return SrAnim_JointMove(&z->anim, b, reverse, 0x400);
}

/* ---- geometry ---------------------------------------------------------- */

static s_SubCharacter* z_npc(const SrZombie* z)
{
    return &g_SysWork.npcs[z->slot];
}

static int z_yaw_to_player(const SrZombie* z)
{
    const s_SubCharacter* p   = &g_SysWork.playerWork.player;
    const s_SubCharacter* npc = z_npc(z);

    return Sr_ReYawFromSh(ratan2(p->position.vx - npc->position.vx, p->position.vz - npc->position.vz) & 0xFFF);
}

static int32_t z_dist_re(const SrZombie* z)
{
    const s_SubCharacter* p   = &g_SysWork.playerWork.player;
    const s_SubCharacter* npc = z_npc(z);

    return Sr_Q12ToRe(abs(p->position.vx - npc->position.vx) + abs(p->position.vz - npc->position.vz));
}

static int z_facing_player(const SrZombie* z, int half)
{
    return abs(SrCtl_AngleDelta(z->angle, z_yaw_to_player(z))) <= half;
}

static int z_los(const SrZombie* z)
{
    const s_SubCharacter* p   = &g_SysWork.playerWork.player;
    const s_SubCharacter* npc = z_npc(z);
    s_RayTrace            tr;
    VECTOR3               from, to;
    int32_t               d;

    from.vx = npc->position.vx;
    from.vy = npc->position.vy - Q12(1.3f);
    from.vz = npc->position.vz;
    to.vx   = p->position.vx;
    to.vy   = p->position.vy - Q12(1.2f);
    to.vz   = p->position.vz;
    d       = abs(to.vx - from.vx) + abs(to.vz - from.vz);
    if (Ray_TraceQuery(&tr, &from, &to) && tr.hitDistance < (d * 7) / 10 - Q12(0.3f))
        return 0;
    return 1;
}

/* turn_toward_target (EC:143). */
static void z_turn_to(SrZombie* z, int target, int step)
{
    int d = SrCtl_AngleDelta(z->angle, target);

    if (d > step)
        z->angle = (int16_t)((z->angle + step) & 0xFFF);
    else if (d < -step)
        z->angle = (int16_t)((z->angle - step) & 0xFFF);
}

/* Add_speedXZ: owed to collision at the end of the frame. */
static void z_add_speed(SrZombie* z, int speed, int dirOff)
{
    int     a = (z->angle + dirOff) & 0xFFF;
    int32_t q = Sr_ReToQ12(speed);

    z->accX += (q * Math_Cos(a)) >> 12;
    z->accZ -= (q * Math_Sin(a)) >> 12;
}

/* entity_apply_anim_vertex (PA:1125): pos = grab point + RotY(angle) * slot displacement. */
static void z_anim_vertex(int32_t gx, int32_t gz, int angle, const SrAnim* a, int32_t* ox, int32_t* oz)
{
    int32_t dx = Sr_ReToQ12(a->disp[0]);
    int32_t dz = Sr_ReToQ12(a->disp[2]);
    int32_t c  = Math_Cos(angle & 0xFFF);
    int32_t s  = Math_Sin(angle & 0xFFF);

    *ox = gx + ((dx * c + dz * s) >> 12);
    *oz = gz + ((-dx * s + dz * c) >> 12);
}

/* ---- SH slot ----------------------------------------------------------- */

static void z_sync_npc(SrZombie* z)
{
    s_SubCharacter* npc = z_npc(z);
    int             alive = z->state != ZS_DEAD && z->state != ZS_DIE && z->health >= 0;

    npc->rotation.vy = (q3_12)Sr_ShYawFromRe(z->angle);
    npc->health      = alive ? Q12((z->health > 0) ? z->health : 1) : Q12(0.0f);
    /* The radio tracks any npc whose health is not negative (npc_main.c:563),
     * so a corpse at 0 hissed for as long as it lay in the room. */
    if (alive)
        npc->flags &= ~CharaFlag_NoRadioStatic;
    else
        npc->flags |= CharaFlag_NoRadioStatic;
    npc->collision.state = alive ? CharaCollisionState_Npc : CharaCollisionState_Ignore;
    npc->collision.box.top = (z->prone || !alive) ? Q12(-0.5f) : Q12(-1.6f);
    npc->model.anim.flags |= AnimFlag_Visible;
}

static void z_free(SrZombie* z)
{
    s_SubCharacter* npc = z_npc(z);

    if (npc->model.charaId == SR_Z_CHARA)
    {
        npc->model.charaId = Chara_None;
        g_PcNpcDebugSpawned[z->slot] = 0;
    }
    if (s_grabber == (int)(z - s_z))
        s_grabber = -1;
    z->live = 0;
}

static int z_spawn(int home, int32_t x, int32_t y, int32_t z0, int angle, int prone)
{
    SrZombie*       z = NULL;
    s_SubCharacter* npc;
    int             i, slot = -1;

    for (i = 0; i < SR_Z_MAX; i++)
    {
        if (!s_z[i].live)
        {
            z = &s_z[i];
            break;
        }
    }
    /* Top-down, so SH's own spawner (lowest free npcFlags slot, capped at
     * npcFlagsId) never reaches a zombie. Zombies set no npcFlags bit: they
     * must not count against the map's monster cap. */
    for (i = NPC_COUNT_MAX - 1; i >= 0 && z != NULL; i--)
    {
        if (g_SysWork.npcs[i].model.charaId == Chara_None && !(g_SysWork.npcFlags & (1u << i)))
        {
            slot = i;
            break;
        }
    }
    if (z == NULL || slot < 0)
        return 0;

    memset(z, 0, sizeof(*z));
    z->live    = 1;
    z->slot    = (uint8_t)slot;
    z->home    = (uint8_t)home;
    z->variant = (uint8_t)(z_rand() % SR_Z_VARIANTS);
    if (!s_model[z->variant].ok)
        z->variant = 0;
    z->angle   = (int16_t)(angle & 0xFFF);
    z->health  = (int16_t)(s_healthTbl[z_rand() & 0xF] - z_rand() % 22);
    z->stagger = s_staggerTbl[z_rand() & 0x1F];
    z->prone   = (uint8_t)prone;
    z->state   = ZS_ACT;
    z->action  = prone ? ZA_CRAWL : ZA_IDLE;
    z->timer   = (int16_t)(50 + (z_rand() & 0x7F));
    z->weaveIn = (int16_t)((z_rand() & 0x7F) + 10);
    z->pathTick = (uint32_t)z_rand();
    SrAnim_Reset(&z->anim);
    for (i = 0; i < 3; i++)
        z->anim.root[i] = z_mdl(z)->emd.relPos[0][i];
    z_new_motion(z, prone ? 9 : 0);
    z->anim.blend = 0;

    npc = &g_SysWork.npcs[slot];
    memset(npc, 0, sizeof(*npc));
    g_PcNpcDebugSpawned[slot]         = 1;
    npc->model.charaId                = SR_Z_CHARA;
    npc->field_40                     = 31;
    npc->attackReceived               = NO_VALUE;
    npc->position.vx                  = x;
    npc->position.vy                  = y;
    npc->position.vz                  = z0;
    npc->collision.box.bottom         = Q12(0.0f);
    npc->collision.box.offsetY        = Q12(-1.1f);
    npc->collision.cylinder.radius    = Sr_ReToQ12(z->variant == 1 ? 322 : 422);
    npc->collision.cylinder.field_2   = Q12(0.23f);
    z_sync_npc(z);
    s_lastSpawned = z;
    return 1;
}

/* A zombie placed inside furniture or a wall cannot take a step: try a short
 * one each way through the same mover it walks with (which also sees the
 * other characters) and reject the spot when most of them are blocked. A spot
 * against one wall still leaves three ways open. */
static int z_spot_free(SrZombie* z)
{
    static const int8_t d[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    s_SubCharacter*     npc     = z_npc(z);
    VECTOR3             home    = npc->position;
    int                 blocked = 0, i;

    for (i = 0; i < 4; i++)
    {
        s_CollisionResult res;
        int32_t           step = Q12(0.15f);
        int32_t           got;

        npc->position     = home;
        npc->moveSpeed    = 0;
        npc->fallSpeed    = 0;
        npc->headingAngle = npc->rotation.vy;
        func_8005CB20(npc, &res, (q3_12)(d[i][0] * step), (q3_12)(d[i][1] * step));
        got = abs(npc->position.vx - home.vx) + abs(npc->position.vz - home.vz);
        if (got * 2 < step)
            blocked++;
    }
    npc->position  = home;
    npc->fallSpeed = 0;
    return blocked < 3;
}

/* ---- per-room spawning ------------------------------------------------- */

static void z_scan_map(void)
{
    s_EventData* ev;
    int          i;

    memset(s_roomAlive, -1, sizeof(s_roomAlive));
    memset(s_roomPresent, 0, sizeof(s_roomPresent));
    memset(s_roomSave, 0, sizeof(s_roomSave));
    if (g_MapOverlayHdr.mapEvents == NULL || g_MapOverlayHdr.mapPoints == NULL || g_MapOverlayHdr.mapRoomIdxGet == NULL)
        return;
    for (ev = g_MapOverlayHdr.mapEvents, i = 0; ev->triggerType != TriggerType_EndOfArray && i < 512; ev++, i++)
    {
        if (ev->sysState == SysState_SaveMenu1)
        {
            const s_MapPoint2d* pt = &g_MapOverlayHdr.mapPoints[ev->pointOfInterestIdx];
            int room = g_MapOverlayHdr.mapRoomIdxGet(pt->positionX, pt->positionZ);

            s_roomSave[room & (SR_Z_ROOMS - 1)] = 1;
            SH_DBG("[SR] zombies: room %d has a save point (no zombies)", room);
        }
    }
}

static int z_point_count(void)
{
    s_EventData* ev;
    int          i, n = 0;

    if (g_MapOverlayHdr.mapEvents == NULL)
        return 0;
    for (ev = g_MapOverlayHdr.mapEvents, i = 0; ev->triggerType != TriggerType_EndOfArray && i < 512; ev++, i++)
    {
        if (ev->pointOfInterestIdx + 1 > n)
            n = ev->pointOfInterestIdx + 1;
    }
    return n;
}

static int z_floor(int32_t x, int32_t z, int32_t* y)
{
    s_CollisionSurface s;

    Collision_SurfaceGet(&s, x, z);
    if (s.groundHeight >= Q12(8.0f))
        return 0;
    *y = s.groundHeight;
    return 1;
}

static int z_clear_path(int32_t x0, int32_t y0, int32_t z0, int32_t x1, int32_t z1)
{
    s_RayTrace tr;
    VECTOR3    a, b;

    a.vx = x0;
    a.vy = y0 - Q12(0.8f);
    a.vz = z0;
    b.vx = x1;
    b.vy = y0 - Q12(0.8f);
    b.vz = z1;
    return !Ray_TraceQuery(&tr, &a, &b);
}

static int z_far_from_others(int32_t x, int32_t z)
{
    int i;

    for (i = 0; i < SR_Z_MAX; i++)
    {
        const s_SubCharacter* n;

        if (!s_z[i].live)
            continue;
        n = &g_SysWork.npcs[s_z[i].slot];
        if (abs(n->position.vx - x) + abs(n->position.vz - z) < Q12(0.9f))
            return 0;
    }
    return 1;
}

/* Known-good floor of the room: the map's own monster spawns and its points
 * (door landings, item and event spots), jittered so several zombies never
 * share a spot, and never next to the player. Returns how many spawned, or -1
 * if the room's collision is not streamed in yet. */
static int z_spawn_room(int room, int count)
{
    int32_t cx[96], cz[96], cy[96];
    int     nc = 0, i, k, spawned = 0, tries;
    int     points = z_point_count();
    const s_SubCharacter* p = &g_SysWork.playerWork.player;
    int     anyFloor = 0;

    for (i = 0; i < 2 * 16 && nc < 96; i++)
    {
        const s_SpawnInfo* si = &g_MapOverlayHdr.charaSpawnInfos[i / 16][i % 16];

        if (si->flags == 0)
            continue;
        if (g_MapOverlayHdr.mapRoomIdxGet(si->positionX, si->positionZ) != room)
            continue;
        cx[nc] = si->positionX;
        cz[nc] = si->positionZ;
        nc++;
    }
    for (i = 0; i < points && nc < 96; i++)
    {
        const s_MapPoint2d* pt = &g_MapOverlayHdr.mapPoints[i];

        if (g_MapOverlayHdr.mapRoomIdxGet(pt->positionX, pt->positionZ) != room)
            continue;
        cx[nc] = pt->positionX;
        cz[nc] = pt->positionZ;
        nc++;
    }

    for (i = 0, k = 0; i < nc; i++)
    {
        int32_t y;

        if (!z_floor(cx[i], cz[i], &y))
            continue;
        anyFloor = 1;
        if (abs(cx[i] - p->position.vx) + abs(cz[i] - p->position.vz) < SR_Z_SPAWN_NEAR)
            continue;
        cx[k] = cx[i];
        cz[k] = cz[i];
        cy[k] = y;
        k++;
    }
    nc = k;
    if (!anyFloor && nc == 0 && points > 0)
        return -1;
    if (nc == 0)
        return 0;

    for (tries = 0; spawned < count && tries < count * 12; tries++)
    {
        int     c  = z_rand() % nc;
        int32_t x  = cx[c] + ((z_rand() % 2001) - 1000) * Q12(1.2f) / 1000;
        int32_t zz = cz[c] + ((z_rand() % 2001) - 1000) * Q12(1.2f) / 1000;
        int32_t y;

        if (tries >= count * 8)
        {
            x  = cx[c];
            zz = cz[c];
        }
        if (!z_floor(x, zz, &y) || abs(y - cy[c]) > Q12(0.4f))
            continue;
        if (g_MapOverlayHdr.mapRoomIdxGet(x, zz) != room)
            continue;
        if (!z_clear_path(cx[c], cy[c], cz[c], x, zz) && (x != cx[c] || zz != cz[c]))
            continue;
        if (abs(x - p->position.vx) + abs(zz - p->position.vz) < SR_Z_SPAWN_NEAR || !z_far_from_others(x, zz))
            continue;
        if (!z_spawn(room, x, y, zz, z_rand() & 0xFFF, 0))
            break;
        if (!z_spot_free(s_lastSpawned))
        {
            z_free(s_lastSpawned);
            continue;
        }
        spawned++;
    }
    SH_DBG("[SR] zombies: room %d spawned %d of %d (%d floor spots)", room, spawned, count, nc);
    return spawned;
}

static void z_rooms_frame(void)
{
    int room, i;

    if (g_SavegamePtr == NULL)
        return;
    if (s_mapIdx != g_SavegamePtr->mapIdx)
    {
        for (i = 0; i < SR_Z_MAX; i++)
            if (s_z[i].live)
                z_free(&s_z[i]);
        s_mapIdx = g_SavegamePtr->mapIdx;
        z_scan_map();
        s_spawnRetry = 0;
    }

    /* A door (GameBoot_NpcClear) or SH's distance cleanup took the slot: the
     * zombie leaves with it and comes back when its room is entered again. */
    for (i = 0; i < SR_Z_MAX; i++)
    {
        SrZombie* z = &s_z[i];

        if (z->live && g_SysWork.npcs[z->slot].model.charaId != SR_Z_CHARA)
        {
            if (z->state != ZS_DEAD)
                s_roomPresent[z->home] = 0;
            z->live = 0;
            if (s_grabber == i)
                s_grabber = -1;
        }
    }

    if (g_SrCfgZombies <= 0)
        return;
    room = (uint8_t)g_SavegamePtr->mapRoomIdx;
    if (room == 0 || s_roomSave[room] || s_roomPresent[room])
        return;
    if (s_roomAlive[room] < 0)
        s_roomAlive[room] = (int8_t)(g_SrCfgZombies > SR_Z_MAX ? SR_Z_MAX : g_SrCfgZombies);
    if (s_roomAlive[room] == 0)
    {
        s_roomPresent[room] = 1;
        return;
    }
    i = z_spawn_room(room, s_roomAlive[room]);
    if (i < 0 && ++s_spawnRetry < 60)
        return;
    s_spawnRetry        = 0;
    s_roomPresent[room] = 1;
}

/* ---- Jill held --------------------------------------------------------- */

int SrZombie_JillHeld(void)
{
    return Sr_Active() && s_grabber >= 0;
}

static void z_jill_place(const SrZombie* z)
{
    s_SubCharacter* p = &g_SysWork.playerWork.player;
    int32_t         x, zz;

    z_anim_vertex(z->grabX, z->grabZ, g_SrPlayer.angle, &g_SrJillAnim, &x, &zz);
    p->position.vx = x;
    p->position.vz = zz;
}

/* player_anim_attack_recoil (PA:16-62), driven from the grabbing zombie. */
static void z_jill_tick(SrZombie* z)
{
    const SrBank* dmg = &z_mdl(z)->emd.damage;
    int           wrapped;

    g_SrPlayer.speed    = 0;
    g_SrPlayer.moveBack = 0;
    if (s_jillAnimIdx < dmg->motionCount)
        wrapped = SrAnim_JointMove(&g_SrJillAnim, dmg, 0, 0x400);
    else
        wrapped = 1;
    z_jill_place(z);

    switch (s_jillPhase)
    {
        case 1:
            if (wrapped)
            {
                s_jillAnimIdx++;
                SrAnim_NewMotion(&g_SrJillAnim, s_jillAnimIdx);
                s_jillPhase = 2;
            }
            break;
        case 3:
            s_jillAnimIdx++;
            SrAnim_NewMotion(&g_SrJillAnim, s_jillAnimIdx);
            s_jillPhase = 4;
            break;
        case 4:
            if (wrapped)
            {
                if (s_jillAnimIdx == 2 || s_jillAnimIdx == 8)
                    g_SrPlayer.angle = (int16_t)((g_SrPlayer.angle + 0x800) & 0xFFF);
                if (s_jillAttackTimer == 0)
                    s_jillAttackTimer = 150;
                s_grabber             = -1;
                s_jillPhase           = 0;
                g_SrPlayer.behavior   = SR_BHV_IDLE;
                g_SrPlayer.phase      = 0;
                g_SrPlayer.hurtPending = 0;
                SrAnim_NewMotion(&g_SrJillAnim, 0);
                SrCtl_SyncWeaponModel();
            }
            break;
        default:
            break;
    }
}

/* RE1 has no kick for Jill outside the leg grab; its kick-off is the only one
 * there is, in the zombie's DAMAGE bank. Returns -1 with no zombie model, 1 on
 * the tick the motion wraps, else 0. */
int SrZombie_JillKickStep(int restart, int* frame)
{
    const SrBank* bank = NULL;
    int           i;

    for (i = 0; i < SR_Z_VARIANTS && bank == NULL; i++)
        if (s_model[i].ok && s_model[i].emd.damage.motionCount > SR_Z_KICK_MOTION)
            bank = &s_model[i].emd.damage;
    if (bank == NULL)
        return -1;
    if (restart)
    {
        SrAnim_NewMotion(&g_SrJillAnim, SR_Z_KICK_MOTION);
        g_SrJillAnim.blend = 0;
    }
    i = SrAnim_JointMove(&g_SrJillAnim, bank, 0, 0x400);
    if (frame != NULL)
        *frame = g_SrJillAnim.frame;
    return i ? 1 : 0;
}

/* ---- the state machine ------------------------------------------------- */

static void z_start_spin(SrZombie* z)
{
    z->state  = ZS_ACT;
    z->action = ZA_SPIN;
    z->sub    = 0;
    z->timer  = (int16_t)((z_rand() & 0x3F) + 30);
    z->immune = 0;
}

static void z_to_crawl(SrZombie* z)
{
    z->state  = ZS_ACT;
    z->action = ZA_CRAWL;
    z->sub    = 0;
    z->immune = 0;
    z_new_motion(z, 14);
}

/* zombie_chase_player / zombie_pushed_back grab test (Z:2088, Z:2124). */
static int z_try_grab(SrZombie* z)
{
    int half  = z->prone ? 512 : 700;
    int range = z->prone ? 2200 : 1500;

    if (s_grabber >= 0 || z->knock || z->grabCd > 0 || g_SrPlayer.deathStage != 0 || SrItems_MenuOpen() ||
        g_SrPlayer.puppet)
        return 0;
    if (z_dist_re(z) > range || !z_facing_player(z, half) || !z_los(z))
        return 0;

    z->angle   = (int16_t)z_yaw_to_player(z);
    z->state   = ZS_GRAB;
    z->sub     = 0;
    return 1;
}

static void z_grab(SrZombie* z)
{
    switch (z->sub)
    {
        case 0:
        {
            int     behind = abs(SrCtl_AngleDelta(g_SrPlayer.angle, z->angle)) <= 0x400;
            int32_t ox, oz;
            s_SubCharacter* npc = z_npc(z);

            z_sound(z, SR_SFX_Z_ROAR);
            z->grabDir = (uint8_t)((z->prone ? 2 : 0) + behind);
            /* snap_player_to_grab_position (EC:845): the grab point is where
             * the current slot's displacement started. */
            z_anim_vertex(0, 0, z->angle, &z->anim, &ox, &oz);
            z->grabX = npc->position.vx - ox;
            z->grabZ = npc->position.vz - oz;
            z_new_motion(z, s_grabAnim[z->grabDir]);
            z->anim.blend = 0;
            z->immune     = 1;
            s_grabber     = (int)(z - s_z);

            g_SrPlayer.behavior = SR_BHV_IDLE;
            g_SrPlayer.phase    = 0;
            g_SrPlayer.aimflags = 0;
            g_SrPlayer.angle    = z->angle;
            SrGun_DropLock();
            s_jillAnimIdx = s_grabJill[z->grabDir];
            s_jillPhase   = 1;
            SrAnim_NewMotion(&g_SrJillAnim, s_jillAnimIdx);
            g_SrJillAnim.blend = 0;
            g_SysWork.playerWork.player.position.vx = z->grabX;
            g_SysWork.playerWork.player.position.vz = z->grabZ;
            z->sub = 1;
        }
        /* fallthrough */
        case 1:
            if (z_move(z, 0))
            {
                z_new_motion(z, z->anim.motion + 1);
                z->anim.blend = 0;
                z->timer      = (s_jillAttackTimer != 0) ? 30 : 105;
                z->biteTick   = 0;
                z->sub        = 3;
            }
            break;
        case 3:
        {
            /* reduce_attack_time_by_btn_press (EC:1481): new presses only, the
             * four face buttons; a held stick used to free Jill in 0.6 s. */
            uint16_t edge = g_SrPad.rawEdge;
            int      mash = ((edge & SR_RAW_DIRS) ? 3 : 0) + ((edge & 0x00F0) ? 2 : 0);

            z_move(z, 0);
            if (z->biteTick-- <= 0)
            {
                int dmg = z->prone ? 6 : 10;
                int hp  = g_SrPlayer.hp - dmg;

                z->biteTick = 18;
                z_sound(z, SR_SFX_Z_BITE);
                if (z->prone && hp < 1)
                    hp = 1;
                if (hp <= 0)
                {
                    SrCtl_SetHp(0);
                    s_grabber   = -1;
                    s_jillPhase = 0;
                    SrHealth_Kill(&g_SysWork.playerWork.player, &g_SysWork.playerWork.extra);
                    z->state  = ZS_ACT;
                    z->action = ZA_EAT;
                    z->sub    = 0;
                    z->immune = 0;
                    z_new_motion(z, 29);
                    return;
                }
                SrCtl_SetHp(hp);
            }
            z->timer -= (int16_t)(1 + mash);
            if (z->timer < 0)
            {
                z_new_motion(z, z->anim.motion + 1);
                z->anim.blend = 0;
                s_jillPhase   = 3;
                z->sub        = 5;
            }
            break;
        }
        case 5:
            if (z_move(z, 0))
            {
                z->immune = 0;
                z->grabCd = 90;
                if (z->prone)
                {
                    z->kickedBack = 12;
                    z_to_crawl(z);
                }
                else
                {
                    /* long_push_back (Z:835): anim 7 from slot 12, backing off. */
                    z->state  = ZS_HIT;
                    z->react  = 6;
                    z->sub    = 0;
                    z->timer  = 0;
                    z_new_motion(z, 7);
                    z->anim.frame = 12;
                }
                return;
            }
            break;
    }

    {
        s_SubCharacter* npc = z_npc(z);
        int32_t         x, zz;

        z_anim_vertex(z->grabX, z->grabZ, z->angle, &z->anim, &x, &zz);
        npc->position.vx = x;
        npc->position.vz = zz;
    }
}

/* entity_pathfind_update (EC:330): four clear cone checks in a 16-tick cycle. */
static void z_sight(SrZombie* z)
{
    int t = (int)(z->pathTick++ & 0xF);

    if (z->aware || g_SrPlayer.deathStage != 0)
        return;
    /* SR: RE rooms are small enough that the cone always found Jill; in SH's
     * larger rooms a zombie facing away wandered for 10 s with her close by. */
    if (t == 0 && z_dist_re(z) < 4100 && z_los(z))
    {
        z->aware = 1;
        return;
    }
    if (t < 4)
    {
        if (z_dist_re(z) < SR_Z_SIGHT_RE && z_facing_player(z, 1512) && z_los(z))
            z->losCnt++;
        else
            z->losCnt = 0;
        if (t == 3 && z->losCnt >= 4)
        {
            z->aware = 1;
            SH_DBG("[SR] zombie %d sees Jill at %d RE", (int)(z - s_z), (int)z_dist_re(z));
        }
    }
    else
    {
        z->losCnt = 0;
    }
}

static void z_act(SrZombie* z)
{
    int target = z_yaw_to_player(z);

    if (z->action != ZA_EAT && z->action != ZA_FALL && z_try_grab(z))
    {
        z_grab(z);
        return;
    }
    z_sight(z);

    /* zombie_walk1 (Z:2607). */
    if (z->aware && !z->prone && z->action != ZA_EAT && z->action != ZA_FALL)
    {
        if (z->knock)
        {
            z->action = ZA_FALL;
            z->sub    = 0;
        }
        else if (s_grabber >= 0 && s_grabber != (int)(z - s_z) && z_dist_re(z) < 800 && z->action != ZA_WAIT)
        {
            z->action = ZA_WAIT;
            z->timer  = 60;
            z_new_motion(z, 0);
        }
        else if (z->action != ZA_SPIN && z->action != ZA_WAIT && z_dist_re(z) < 3000 && !z_facing_player(z, 1024))
        {
            z_start_spin(z);
        }
        else if (z->action == ZA_IDLE || z->action == ZA_SHAMB)
        {
            z->action = ZA_CHASE;
            z->sub    = 0;
        }
    }

    switch (z->action)
    {
        case ZA_IDLE:
            if (z->anim.motion != 0)
                z_new_motion(z, 0);
            z_move(z, 0);
            if (--z->timer <= 0)
            {
                z->action = ZA_SHAMB;
                z->timer  = (int16_t)(300 + (z_rand() & 0x7F));
                z_new_motion(z, 1);
            }
            break;

        case ZA_SHAMB:
            z_move(z, 0);
            if (z->anim.frame == 13)
                z_sound(z, SR_SFX_Z_STEP_L);
            if (z->anim.frame >= 15)
                z_add_speed(z, 20, 0);
            if (z->stuckTicks > 60)
            {
                z->angle      = (int16_t)((z->angle + 24 * ((z_rand() & 1) ? 1 : -1) * 8) & 0xFFF);
                z->stuckTicks = 0;
            }
            if (--z->timer <= 0)
            {
                z->action = ZA_IDLE;
                z->timer  = (int16_t)(50 + (z_rand() & 0x7F));
            }
            break;

        case ZA_CHASE:
            /* zombie_chase_walk (Z:926): anim 2 once, then the anim 3 loop. */
            if (z->sub == 0)
            {
                z_new_motion(z, 2);
                z->sub = 1;
            }
            if (z->sub == 1)
            {
                if (z_move(z, 0))
                {
                    z_new_motion(z, 3);
                    z->sub = 2;
                }
                break;
            }
            z_move(z, 0);
            if (z->anim.frame == 8 || z->anim.frame == 29)
                z_sound(z, (z->anim.frame == 8) ? SR_SFX_Z_STEP_L : SR_SFX_Z_STEP_R);
            /* entity_update_wander_turn (EC:381): pressed against something for
             * 60 ticks, turn one way at turn speed until it walks freely again. */
            if (z->spinDir != 0)
            {
                z->angle = (int16_t)((z->angle + z->spinDir * 24) & 0xFFF);
                z_add_speed(z, 45, 0);
                if (z->stuckTicks != 0)
                    z->spinOk = 0;
                else if (++z->spinOk >= 10)
                    z->spinDir = 0;
            }
            else if (z->stuckTicks > 60)
            {
                z->spinDir    = (int8_t)((z_rand() & 0x40) ? -1 : 1);
                z->spinOk     = 0;
                z->stuckTicks = 0;
            }
            else if (z->weaveLeft > 0)
            {
                /* zombie_walk1 still turns toward the target before the weave
                 * turns away (Z:2636, Z:979), so the net drift is 24, not 48. */
                z->weaveLeft--;
                z_turn_to(z, target, 24);
                z_turn_to(z, (target + 0x800) & 0xFFF, 48);
                z_add_speed(z, 10, 0);
            }
            else
            {
                if (--z->weaveIn <= 0)
                {
                    z->weaveLeft = (int16_t)((z_rand() & 0xF) + 20);
                    z->weaveIn   = (int16_t)((z_rand() & 0x7F) + 10);
                }
                z_turn_to(z, target, 24);
                z_add_speed(z, 45, 0);
            }
            break;

        case ZA_SPIN:
            /* fast_player_facing (Z:1041). */
            if (z->anim.motion != 3)
                z_new_motion(z, 3);
            z_move(z, 0);
            z_turn_to(z, target, 0x54);
            if (--z->timer <= 0 || z_facing_player(z, 0x54))
            {
                z->action = ZA_CHASE;
                z->sub    = 2;
            }
            break;

        case ZA_WAIT:
            z_move(z, 0);
            if (--z->timer <= 0)
            {
                z->action = ZA_CHASE;
                z->sub    = 0;
            }
            break;

        case ZA_FALL:
            /* zombie_falldown (Z:3071): fall, lie, get up backwards, spin. */
            switch (z->sub)
            {
                case 0:
                    z->knock  = 0;
                    z->immune = 1;
                    z_new_motion(z, 8);
                    z_moan(z);
                    z->sub = 1;
                    /* fallthrough */
                case 1:
                    z_add_speed(z, 20, 0x800);
                    if (z->anim.frame == 0x1A)
                        z_sound(z, SR_SFX_Z_THUD);
                    if (z_move(z, 0))
                    {
                        z->timer  = (int16_t)(s_lieTbl[z_rand() & 0xF] * 30);
                        z->immune = 0;
                        z->sub    = 2;
                    }
                    break;
                case 2:
                    if (--z->timer <= 0)
                        z->sub = 3;
                    break;
                case 3:
                    z->immune = 1;
                    z_new_motion(z, 8);
                    z->anim.blend = 0;
                    z->sub        = 4;
                    /* fallthrough */
                case 4:
                    z_add_speed(z, 20, 0x800);
                    if (z_move(z, 1))
                        z_start_spin(z);
                    break;
            }
            break;

        case ZA_EAT:
            if (z->anim.motion == 29 && z_move(z, 0))
                z_new_motion(z, 30);
            else if (z->anim.motion != 29)
                z_move(z, 0);
            break;

        case ZA_CRAWL:
            /* zombie_pushback_stagger (Z:3366): crawl at 20, turning 8. */
            if (z->anim.motion != 14)
                z_new_motion(z, 14);
            z_move(z, 0);
            if (z->anim.frame == 7 || z->anim.frame == 0x18)
                z_sound(z, SR_SFX_Z_STEP_R);
            if (z->aware)
            {
                z_turn_to(z, target, 8);
                z_add_speed(z, 20, 0);
            }
            break;
    }
}

/* zombie_damaged reactions (Z:1120): short push back, push and stagger, push
 * and drop (prone), explode leg and drop, and the post-grab long push back. */
static void z_hit(SrZombie* z)
{
    int wrapped;

    switch (z->react)
    {
        case 0: /* short_push_back: anim 4 front, 5 behind */
        case 1:
            if (z->sub == 0)
            {
                z_new_motion(z, z->react == 0 ? 4 : 5);
                z->sub = 1;
            }
            if (z->anim.frame < 10)
                z_add_speed(z, 15, z->react == 0 ? 0x800 : 0);
            break;
        case 2: /* push_and_stagger: 7 backward when hit from the front, 6 forward */
        case 3:
            if (z->sub == 0)
            {
                z_new_motion(z, z->react == 2 ? 7 : 6);
                z->sub = 1;
            }
            z_add_speed(z, z->anim.frame < 5 ? 105 : 15, z->react == 2 ? 0x800 : 0);
            break;
        case 4: /* push_and_drop */
            if (z->sub == 0)
            {
                z_new_motion(z, 15);
                z->sub = 1;
            }
            break;
        case 5: /* explode_leg_and_drop */
            if (z->sub == 0)
            {
                z_new_motion(z, 8);
                z_sound(z, SR_SFX_Z_HEAD);
                z->sub = 1;
            }
            z_add_speed(z, 20, 0x800);
            break;
        case 6: /* long_push_back */
            z_add_speed(z, z->timer++ < 6 ? 30 : 15, 0x800);
            break;
    }

    wrapped = z_move(z, 0);
    if (z->anim.frame >= 0x14 && z->react != 5)
        z->immune = 0;
    if (!wrapped)
        return;

    z->immune = 0;
    if (z->react == 5)
    {
        z->prone = 1;
        z_to_crawl(z);
    }
    else if (z->react == 4 || z->prone)
    {
        z_to_crawl(z);
    }
    else
    {
        z_start_spin(z);
    }
}

static void z_die(SrZombie* z)
{
    if (z->sub == 0)
    {
        static const uint8_t anim[3] = { 8, 10, 16 };

        z_new_motion(z, anim[z->dieKind]);
        z_moan(z);
        z->immune = 1;
        z->sub    = 1;
    }
    if (z->dieKind == 1)
        z_add_speed(z, z->anim.frame < 5 ? 110 : 20, 0x800);
    else if (z->dieKind == 0)
        z_add_speed(z, 20, 0x800);
    if (z->anim.frame == 8 && z->dieKind == 0)
        z_sound(z, SR_SFX_Z_STEP_L);
    if (z->anim.frame == 0x1A)
        z_sound(z, SR_SFX_Z_THUD);
    if (!z_move(z, 0))
        return;

    /* zombie_dead_animation (Z:1315): one plain fall in four gets back up
     * as a crawler. */
    if (z->dieKind == 0 && !z->headless && (z_rand() & 3) == 0)
    {
        z->health = 1;
        z->prone  = 1;
        z->immune = 0;
        z_to_crawl(z);
        SH_DBG("[SR] zombie %d gets back up crawling", (int)(z - s_z));
        return;
    }
    z->state  = ZS_DEAD;
    z->health = -1;
    if (s_roomAlive[z->home] > 0)
        s_roomAlive[z->home]--;
    SH_DBG("[SR] zombie %d dead (room %d: %d left)", (int)(z - s_z), z->home, s_roomAlive[z->home]);
}

void SrZombie_Tick(void)
{
    int i;

    if (!Sr_Active() || !s_ready)
        return;
    if (s_jillAttackTimer > 0)
        s_jillAttackTimer--;

    for (i = 0; i < SR_Z_MAX; i++)
    {
        SrZombie*       z = &s_z[i];
        s_SubCharacter* npc;

        if (!z->live)
            continue;
        npc = z_npc(z);
        /* Whatever SH's ray put on the slot is resolved by SrZombie_OnShot;
         * the leftovers (SH monster swipes) are dropped. */
        if (npc->attackReceived != NO_VALUE && npc->damage.amount > 0)
            z_on_shot(z, s_lastWeapon, s_lastAim);
        npc->damage.amount  = 0;
        npc->attackReceived = NO_VALUE;
        if (z->moanCd > 0)
            z->moanCd--;
        if (z->grabCd > 0)
            z->grabCd--;
        if (z->kickedBack > 0)
        {
            z->kickedBack--;
            z_add_speed(z, 40, 0x800);
        }

        switch (z->state)
        {
            case ZS_ACT:  z_act(z);  break;
            case ZS_HIT:  z_hit(z);  break;
            case ZS_DIE:  z_die(z);  break;
            case ZS_GRAB: z_grab(z); break;
            default:      break;
        }
        z_sync_npc(z);
    }

    /* Jill's half of the grab runs after the zombies so a release that wraps
     * on the zombie's side the same tick still reaches her. */
    if (s_grabber >= 0)
    {
        if (s_z[s_grabber].live)
        {
            z_jill_tick(&s_z[s_grabber]);
        }
        else
        {
            s_grabber   = -1;
            s_jillPhase = 0;
            g_SrPlayer.behavior = SR_BHV_IDLE;
            g_SrPlayer.phase    = 0;
            SrAnim_NewMotion(&g_SrJillAnim, 0);
        }
    }
}



void SrZombie_Frame(void)
{
    int i;

    if (!Sr_Active() || !s_ready)
        return;
    z_rooms_frame();

    for (i = 0; i < SR_Z_MAX; i++)
    {
        SrZombie*         z = &s_z[i];
        s_SubCharacter*   npc;
        s_CollisionResult res;
        int32_t           want, got, x0, z0;

        if (!z->live)
            continue;
        npc = z_npc(z);
        if (z->state == ZS_GRAB)
        {
            z->accX = z->accZ = 0;
            continue;
        }
        x0 = npc->position.vx;
        z0 = npc->position.vz;
        npc->moveSpeed    = 0;
        npc->headingAngle = npc->rotation.vy;
        npc->fallSpeed   += Q12_MULT_PRECISE(g_DeltaTime, Q12(9.8f));
        func_8005CB20(npc, &res, (q3_12)CLAMP(z->accX, -Q12(4.0f), Q12(4.0f)),
                      (q3_12)CLAMP(z->accZ, -Q12(4.0f), Q12(4.0f)));

        want = abs(z->accX) + abs(z->accZ);
        got  = abs(npc->position.vx - x0) + abs(npc->position.vz - z0);
        /* Frames between RE ticks carry no motion and say nothing about it:
         * resetting on them kept the count at 1 above 30 fps. */
        if (want > 0)
            z->stuckTicks = (got * 3 < want * 2) ? (int16_t)(z->stuckTicks + 1) : 0;
        z->accX = z->accZ = 0;
    }
}

void SrZombie_Reset(void)
{
    int i;

    for (i = 0; i < SR_Z_MAX; i++)
    {
        if (s_z[i].live)
            z_free(&s_z[i]);
    }
    memset(s_z, 0, sizeof(s_z));
    s_grabber         = -1;
    s_jillAttackTimer = 0;
    s_jillPhase       = 0;
    s_mapIdx          = -1;
}

int SrZombie_IsZombieNpc(int npcIdx)
{
    int i;

    for (i = 0; i < SR_Z_MAX; i++)
    {
        if (s_z[i].live && s_z[i].slot == npcIdx)
            return i;
    }
    return -1;
}

/* apply_weapon_damage (WD:312) + enemy_hit_reaction_zombie (WD:1164) for one
 * shot SH's ray put on a zombie slot. */
static int s_lastWeapon = SR_WPN_BERETTA;
static int s_lastAim    = 0x40;

static void z_on_shot(SrZombie* z, int reWeapon, int aimflags)
{
    int zi = (int)(z - s_z);
    int dmg, hit, kind, dist;

    z_npc(z)->damage.amount  = 0;
    z_npc(z)->attackReceived = NO_VALUE;
    if (z->immune || z->state == ZS_DIE || z->state == ZS_DEAD || z->state == ZS_GRAB)
        return;
    /* Only an aim-down shot reaches a zombie on the floor (WD:358). */
    if (z->prone && aimflags != 0x20)
        return;

    switch (reWeapon)
    {
        case SR_WPN_SHOTGUN: dmg = 53;  hit = 2; break;
        case SR_WPN_PYTHON:  dmg = 130; hit = 2; break;
        default:             dmg = 9 + 3; hit = 1; break;
    }
    kind = hit + ((aimflags & 0x40) ? 2 : (aimflags & 0x80) ? 4 : 0);
    dist = z_dist_re(z);

    if (!z->prone && ((reWeapon == SR_WPN_SHOTGUN && dist < 3000 && (aimflags & 0xC0)) ||
                      (reWeapon == SR_WPN_PYTHON && (aimflags & 0x40))))
    {
        z->health   = -300;
        z->headless = 1;
        z_sound(z, SR_SFX_Z_HEAD);
    }
    else
    {
        z->health = (int16_t)(z->health - dmg);
    }
    z->aware = 1;

    if (g_SrCfgDebug)
        SH_DBG("[SR] zombie %d hit: wpn %d aim 0x%02X dmg %d -> hp %d", zi, reWeapon, aimflags, dmg, z->health);

    if (z->health < 0)
    {
        z->state   = ZS_DIE;
        z->sub     = 0;
        z->dieKind = z->prone ? 2 : (z->headless && z_facing_player(z, 0x400)) ? 1 : 0;
        return;
    }

    /* A downed zombie that is shot gets straight back up (Z:1120 branch 1). */
    if (z->state == ZS_ACT && z->action == ZA_FALL)
    {
        z_moan(z);
        z->sub = 3;
        return;
    }

    if (hit == 1 && !z->prone && --z->stagger == 0)
    {
        z->knock   = 1;
        z->stagger = s_staggerTbl[z_rand() & 0x1F];
    }

    z->react = s_reactTbl[(kind & 7) + (z->prone ? 6 : 0)];
    if (((kind - 1) & 2) && !z_facing_player(z, 0x400) && (z->react == 0 || z->react == 2))
        z->react++;
    if (z->react == 5 && z->prone)
        z->react = 4;
    z->state  = ZS_HIT;
    z->sub    = 0;
    z->timer  = 0;
    z->immune = 1;
    z_moan(z);
}

void SrZombie_AfterShot(int reWeapon, int aimflags)
{
    int i;

    s_lastWeapon = reWeapon;
    s_lastAim    = aimflags;
    if (!Sr_Active() || !s_ready)
        return;
    for (i = 0; i < SR_Z_MAX; i++)
    {
        SrZombie* z = &s_z[i];

        if (z->live && z_npc(z)->attackReceived != NO_VALUE)
            z_on_shot(z, reWeapon, aimflags);
    }
}

void SrZombie_DrawAll(void)
{
    int i, j;

    if (!Sr_Active() || !s_ready)
        return;

    for (i = 0; i < SR_Z_MAX; i++)
    {
        SrZombie*            z = &s_z[i];
        SrZombieModel*       m;
        const SrDrawMesh*    body[SR_JOINTS];
        const s_SubCharacter* npc;
        int32_t              pos[3];

        if (!z->live)
            continue;
        m   = &s_model[s_model[z->variant].ok ? z->variant : 0];
        npc = z_npc(z);
        if (!(npc->model.anim.flags & AnimFlag_Visible))
            continue;
        if (m->builtPct != g_SrCfgScalePct)
        {
            for (j = 0; j < SR_JOINTS; j++)
                SrRig_MeshBuild(&m->emd.mesh[j], &m->body[j], m->skin.slot);
            m->builtPct = g_SrCfgScalePct;
        }
        if (!SrSkin_Ensure(&m->skin))
            continue;
        for (j = 0; j < SR_JOINTS; j++)
            body[j] = (z->headless && j == 2) ? NULL : &m->body[j];
        pos[0] = npc->position.vx;
        pos[1] = npc->position.vy;
        pos[2] = npc->position.vz;
        {
            extern int   g_PsyX_NoShadowCast;
            extern float g_PsyX_CharaFade;

            g_PsyX_NoShadowCast = 0;
            g_PsyX_CharaFade    = 0.0f;
            SrRig_DrawInstance(body, &z->anim, &m->emd, pos, z->angle, &g_OrderingTable0[g_ActiveBufferIdx], 1);
        }
    }
}

int SrZombie_ConsoleCmd(const char* s, char* out, int outSize)
{
    int i, n = 0;

    if (strncmp(s, "spawn", 5) == 0)
    {
        const s_SubCharacter* p = &g_SysWork.playerWork.player;
        int                   a = g_SrPlayer.angle;
        int32_t               x = p->position.vx + ((Sr_ReToQ12(3000) * Math_Cos(a)) >> 12);
        int32_t               zz = p->position.vz - ((Sr_ReToQ12(3000) * Math_Sin(a)) >> 12);
        int32_t               y;

        if (!s_ready)
        {
            snprintf(out, (size_t)outSize, "sr zombie: off (EM1100 missing)");
            return 1;
        }
        if (!z_floor(x, zz, &y))
            y = p->position.vy;
        n = z_spawn(g_SavegamePtr != NULL ? (uint8_t)g_SavegamePtr->mapRoomIdx : 0, x, y, zz, (a + 0x800) & 0xFFF,
                    0);
        snprintf(out, (size_t)outSize, "sr zombie spawn: %s", n ? "ok" : "no free slot");
        return 1;
    }
    if (strncmp(s, "clear", 5) == 0)
    {
        for (i = 0; i < SR_Z_MAX; i++)
            if (s_z[i].live)
                z_free(&s_z[i]);
        snprintf(out, (size_t)outSize, "sr zombie clear: done");
        return 1;
    }
    for (i = 0; i < SR_Z_MAX; i++)
        if (s_z[i].live)
            n++;
    snprintf(out, (size_t)outSize, "sr zombie: %d live, grabber %d, room %d alive %d (spawn | clear)", n, s_grabber,
             g_SavegamePtr ? (int)g_SavegamePtr->mapRoomIdx : -1,
             g_SavegamePtr ? s_roomAlive[(uint8_t)g_SavegamePtr->mapRoomIdx] : -1);
    return 1;
}
