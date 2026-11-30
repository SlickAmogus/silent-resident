/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SR_H
#define SR_H

/* Silent Resident: the shared contract between the SR modules (re1data, jill,
 * control, items, ui, audio) and the SH hook sites the integrator adds.
 * Design: pc_port/docs/SilentResident_Design.md.
 *
 * Ownership rule: every symbol below names its OWNER module. Only the owner
 * defines it; everyone else only calls/reads it. This header is the architect's
 * file -- modules do not edit it. A module that needs a private helper puts it
 * in its own sr_<module>_*.h. Any shared change goes through the architect so
 * parallel authors never disagree about a struct layout.
 *
 * Deliberately depends only on <stdint.h>/<stddef.h> and forward-declared SH
 * structs, because the GL overlay files (ui) cannot include game.h next to
 * glad/SDL without type clashes, while the gameplay files include game.h
 * themselves before this header.
 *
 * Numbering: all RE values (angles, pad bits, item ids, behaviour ids, units)
 * are RE1 PC decomp values, so ported code can be checked line by line against
 * the decomp and Resident Doom's main.zs. Conversion to SH happens only at the
 * SH boundary (Sr_ReToQ12, Sr_ShYawFromRe). */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct _SubCharacter; /* s_SubCharacter (include/bodyprog/chara/chara.h) */
struct _PlayerExtra;  /* s_PlayerExtra  (include/game.h) */

/* =========================================================================
 * 0. Constants and unit conversion
 * ========================================================================= */

#define SR_TICK_HZ        30   /* RE1 runs all gameplay/menu logic at 30 Hz */
#define SR_JOINTS         15   /* Jill's animated EMR joints */
#define SR_MESHES         16   /* CHAR11 TMD objects (15 = loose magazine) */
#define SR_MAX_HP         96   /* Jill USA maxHealth */
#define SR_INV_SLOTS      8    /* Jill carries 8 */
#define SR_BOX_SLOTS      48   /* shared item box */
#define SR_STACK_MAX      250  /* stackable cap (decomp 0xFA) */
#define SR_RE_ITEM_COUNT  0x4E /* ids 0..0x4D: every id with a real g_ItemImageLookupTable record */

/* RE world units per SH metre. Measured, not guessed: Jill's idle pose spans
 * feet y~0 to head top y=-2793 RE units [recon_re1_formats 5.3], Harry is ~1.7 m
 * tall, and RE walk 0x5d/tick*30 then lands at ~1.7 m/s, run 0xd2 at ~3.8 m/s,
 * both in SH's own walk/run band. g_SrCfgScalePct scales model AND movement
 * AND ranges together (handoff: one constant, derive everything). */
#define SR_RE_UNITS_PER_M 1640

extern int g_SrCfgScalePct; /* owner: control (sr_core.c); config sr_scale_pct, default 100 */

/* RE units -> SH Q12 world units (1.0 m = 4096). 64-bit so long distances don't overflow. */
static inline int32_t Sr_ReToQ12(int32_t re)
{
    return (int32_t)(((int64_t)re * 4096 * g_SrCfgScalePct) / ((int64_t)SR_RE_UNITS_PER_M * 100));
}
static inline int32_t Sr_Q12ToRe(int32_t q12)
{
    int pct = g_SrCfgScalePct > 0 ? g_SrCfgScalePct : 100;
    return (int32_t)(((int64_t)q12 * SR_RE_UNITS_PER_M * 100) / ((int64_t)4096 * pct));
}

/* Yaw: RE yaw 0 faces +X and walks along (cos a, 0, -sin a) (RotMatrixY); SH
 * moves along (sin s, cos s) of headingAngle (func_8007C0D8). Equal vectors
 * give s = a + 1024. Both are 12-bit (4096 = 360 deg). UNVERIFIED in game: the
 * first M1 run must confirm Jill walks the way she faces; if mirrored, only
 * these two helpers change. */
static inline int Sr_ShYawFromRe(int a) { return (a + 1024) & 0xFFF; }
static inline int Sr_ReYawFromSh(int s) { return (s - 1024) & 0xFFF; }

/* =========================================================================
 * 1. Core: config, gate, frame clock, freeze      (owner: control, sr_core.c)
 * ========================================================================= */

/* Config mirrors. pc_config.c (integrator) parses the keys and writes these,
 * so SR modules never depend on s_PcConfig's layout. */
extern int  g_SrCfgEnabled;      /* silentresident, default 1 on this branch */
extern char g_SrCfgRe1Path[512]; /* re1_path; "" = <gamedata>/re1 */
extern int  g_SrCfgFixedCam;     /* sr_fixed_cam, default 0 (M4 feature, ignored until then) */
extern int  g_SrCfgTitle;        /* sr_title, default 1: RE title splash before SH main menu */
extern int  g_SrCfgStartRibbons; /* sr_start_ribbons, default 3 */
extern int  g_SrCfgDebug;        /* sr_debug, default 0: verbose [SR] SH_DBG tracing */

/* Load RE1 data and init modules. Called once by main_pc.c after config and
 * the gamedata path are known. On ANY missing/corrupt required file it logs
 * once and leaves Sr_Active() false so the game runs as plain pc-port. */
void Sr_Init(void);
void Sr_Shutdown(void);

/* THE gate every hook tests: config on, assets loaded, and not an attract demo
 * (demos replay input recorded against Harry's PSX state machine). */
int Sr_Active(void);

/* Per-frame clock. Sr_FrameBegin (hook H2, MainLoop after PC input
 * post-processing) latches the pad and turns g_DeltaTime into whole RE ticks
 * due this frame (0..4; fractions carry over). Whoever runs SR logic this frame
 * consumes g_SrTicksDue and zeroes it; unconsumed ticks are dropped at the next
 * Sr_FrameBegin so a scripted scene never banks up a burst of RE ticks. */
void Sr_FrameBegin(void);
extern int      g_SrTicksDue;
extern uint32_t g_SrFrame; /* increments in Sr_FrameBegin; lets modules detect "once per frame" */

/* Hook H3, top of SysState_Gameplay_Update. Runs the due RE ticks (pad, death,
 * menus or gameplay behaviour). Returns 1 when an SR menu/prompt/death screen
 * owns the frame: the caller must return immediately (world frozen, Event_Update
 * and SH menu transitions skipped -- the rando-panel pattern). */
int Sr_GameplayFrame(void);

/* For SR UI hosted inside a NON-gameplay sysState (pickup prompt in
 * EventCallback, save-point station in SaveMenu, game over): runs the due ticks
 * of the menu branch only and keeps the world frozen. Returns 1 while any SR
 * menu/prompt is still up. */
int Sr_RunMenuFrame(void);

/* World freeze while an SR menu is up: BgmStatusFlag_Pause + g_PsxPresentLastFrame
 * every tick, g_PcFreezeReleasePending on release (SysState_GamePaused pattern). */
void SrCore_FreezeWorld(void);
void SrCore_ReleaseWorld(void);

/* New game (hook H17): resets every module's RE state. */
void Sr_NewGame(void);

/* Console "sr ..." (hook H23): give/hp/kill/status/where for testing. Writes a
 * one-line reply into out. Returns 1 if the command was recognised. */
int Sr_ConsoleCmd(const char* args, char* out, int outSize);

/* =========================================================================
 * 2. Pad                                          (owner: control, sr_pad.c)
 * ========================================================================= */

/* RE1 PC raw pad word -- what SH buttons are translated into. */
#define SR_RAW_UP      0x1000
#define SR_RAW_RIGHT   0x2000
#define SR_RAW_DOWN    0x4000
#define SR_RAW_LEFT    0x8000
#define SR_RAW_ACTION  0x0080 /* SH controllerConfig.action (+enter in menus) */
#define SR_RAW_CANCEL  0x0040 /* SH run OR cancel: RE shares run/cancel on one button */
#define SR_RAW_AIM     0x0008 /* SH controllerConfig.aim */
#define SR_RAW_STATUS  0x0004 /* SH controllerConfig.item */
#define SR_RAW_DIRS    0xF000

/* Remapped pad (PlayerPad_Update 0x0044e000, remap table 0). */
#define SR_PAD_FWD      0x0001
#define SR_PAD_RIGHT    0x0002
#define SR_PAD_BACK     0x0004
#define SR_PAD_LEFT     0x0008
#define SR_PAD_AIMUP    0x0010
#define SR_PAD_AIMDOWN  0x0020
#define SR_PAD_FIRE     0x0040
#define SR_PAD_CHECK    0x0080
#define SR_PAD_AIM      0x0100
#define SR_PAD_RUN      0x0200
#define SR_PAD_STATUS   0x0800
#define SR_PAD_DECIDE   0x4000
#define SR_PAD_CANCEL   0x8000

typedef struct
{
    uint16_t raw;      /* this tick's raw word */
    uint16_t prevRaw;
    uint16_t rawEdge;  /* raw & ~prevRaw: menu cursor edges */
    uint16_t pad;      /* remapped held */
    uint16_t prevPad;
    uint16_t pressed;  /* pad & ~prevPad: g_PlayerDpadPressed */
    /* Frame->tick bridge: at 60+ fps most frames run no RE tick, so a button
     * tapped and released between ticks must still reach the next tick. */
    uint16_t latchHeld;  /* raw held at the last Sr_FrameBegin */
    uint16_t latchTap;   /* raw bits that went down since the last tick */
} SrPad;

extern SrPad g_SrPad;

void SrPad_Latch(void); /* per frame, from g_Controller0 + controllerConfig (Sr_FrameBegin) */
void SrPad_Tick(void);  /* per RE tick: raw = latchHeld | latchTap, remap, edges, clear latchTap */
void SrPad_Prime(void); /* prevRaw = prevPad = 0xFFFF so a still-held confirm is not a fresh press */

/* =========================================================================
 * 3. RE1 data: files, images, models               (owner: re1data)
 * ========================================================================= */

/* RGBA8 image, top-down rows, w*h*4 bytes, malloc'd. Alpha 0 iff the PSX
 * colour word was 0x0000 (PSX/PsyCross transparency rule), else 255. */
typedef struct
{
    int      w, h;
    uint8_t* rgba;
} SrImage;

/* Resolves g_SrCfgRe1Path (default <gamedata>/re1, see PcPort_GetGameDataPath)
 * and checks the required file list. Returns 1 if everything M1 needs exists. */
int         SrData_Init(void);
const char* SrData_Root(void);
/* Case-insensitive open of a path relative to the RE1 root ("Data/STATUS.TIM",
 * "Enemy/CHAR11.EMD"); RE1 tables and GOG files disagree on case. */
int      SrData_Exists(const char* rel);
uint8_t* SrData_Slurp(const char* rel, size_t* outSize); /* malloc'd, caller free(); NULL on failure */
/* Absolute path for APIs that want a filename (SDL_LoadWAV etc). Returns 0 if missing. */
int SrData_ResolvePath(const char* rel, char* out, size_t outSize);

void SrData_FreeImage(SrImage* img);
/* TIM 4/8/16bpp -> RGBA through CLUT row clutRow (row index inside the TIM's CLUT block). */
int SrData_DecodeTim(const uint8_t* data, size_t size, int clutRow, SrImage* out);
int SrData_LoadTim(const char* rel, int clutRow, SrImage* out);
/* Raw 16bpp PIX (TITLE.PIX 320x240): opaque, no colour key (display_image). */
int SrData_LoadPix16(const char* rel, int w, int h, SrImage* out);
/* 8bpp icon sheet (ITEM_ALL.PIX / ITEM_MIX.PIX, 40x30 per icon) through a TIM's
 * CLUT row (STATUS.TIM row 2). Output: one image 40 wide, 30*count tall; index 0
 * transparent. */
int SrData_LoadIconSheet(const char* pixRel, const char* clutTimRel, int clutRow,
                         SrImage* out, int* outCount);

/* One triangle after GT4 splitting. Indices are into the owning mesh. */
typedef struct
{
    uint16_t v[3];     /* vertex index */
    uint16_t n[3];     /* normal index (per corner) */
    uint8_t  uv[3][2]; /* u,v texel inside the 256x256 TIM */
    uint16_t clut;     /* original cba (row = (clut>>6) - 480) */
    uint16_t tpage;    /* original tsb (page x = tpage & 0xF; abr bits 5-6) */
    uint8_t  mode;     /* original TMD mode: 0x34 GT3, 0x36 GT3 semi, 0x24 FT3, 0x30 G3 (untextured) */
    uint8_t  rgb[3];   /* G3 colour (untextured prims only) */
} SrTri;

typedef struct
{
    int16_t x, y, z, pad;
} SrVec4s;

/* A TMD object in RAW RE units (PSX axes, +Y down, model faces +X). Consumers
 * scale/rebase into their own copies; this stays faithful to the file. */
typedef struct
{
    uint16_t nVert, nNorm, nTri;
    SrVec4s* verts;
    SrVec4s* norms; /* Q12 unit vectors: do NOT <<5 like SH s8 normals */
    SrTri*   tris;
} SrMesh;

/* Animation bank = (EMR header, EDD motion table) pair Joint_move reads. The
 * pointers point into the owning file buffer; sizes allow bounds checks. */
typedef struct
{
    const uint8_t* emr;
    size_t         emrSize; /* bytes from emr to end of file */
    const uint8_t* edd;
    size_t         eddSize;
    int            motionCount;
    int            frameCount;
    int            jointCount;  /* 15 */
    int            frameStride; /* 104 */
} SrBank;

typedef struct
{
    uint8_t* file; /* owns the whole file; banks point into it */
    size_t   fileSize;
    int      jointCount;            /* 15 */
    int8_t   parent[SR_JOINTS];     /* {-1,0,0,2,3,4,2,6,7,0,9,10,0,12,13} from the armature */
    int16_t  relPos[SR_JOINTS][3];  /* bind offset from parent, RE units */
    SrBank   body;                  /* BODY bank (dir[1]/dir[2]) */
    SrBank   damage;                /* DAMAGE bank, emr==NULL when absent (CHAR11: absent) */
    int      meshCount;             /* 16 */
    SrMesh   mesh[SR_MESHES];
    uint8_t* tim;                   /* points into file at dir[4] */
    size_t   timSize;
} SrEmd;

typedef struct
{
    uint8_t* file;
    size_t   fileSize;
    int      reWeaponId;
    SrBank   bank; /* WEAPON bank (EMR at file+0, EDD at dir[0]) */
    SrMesh   hand; /* TMD object 0: replaces joint 14 when reWeaponId != 0 */
} SrEmw;

typedef struct
{
    SrImage tex;      /* its own 8bpp TIM, CLUT row 0 */
    int     meshCount; /* 1 or 2 */
    SrMesh  mesh[2];
} SrIvm;

extern SrEmd g_SrJillEmd; /* Enemy/CHAR11.EMD, loaded by SrData_LoadJill */

int SrData_LoadJill(void); /* CHAR11 + W10/W12/W13; 1 on success */
/* Weapon EMW by RE weapon id via the decomp's Jill path table
 * (0 W10, 1 W11, 2 W12, 3 W13, 4/5 W14, 6 W15 ...). Loaded lazily, cached.
 * NULL if the file is missing (caller treats the weapon as unavailable). */
const SrEmw* SrData_Weapon(int reWeaponId);
int  SrData_LoadEmd(const char* rel, SrEmd* out);
int  SrData_LoadEmw(const char* rel, int reWeaponId, SrEmw* out);
int  SrData_ParseTmd(const uint8_t* tmd, size_t size, int objIdx, SrMesh* out);
int  SrData_LoadIvm(const char* rel, SrIvm* out); /* Item_m2/I##V.IVM */
void SrData_FreeMesh(SrMesh* m);
void SrData_FreeIvm(SrIvm* ivm);
/* Frees an SrEmd/SrEmw from SrData_LoadEmd/LoadEmw and zeroes it. */
void SrData_FreeEmd(SrEmd* e);
void SrData_FreeEmw(SrEmw* w);
/* Releases g_SrJillEmd and the weapon cache (Sr_Shutdown). */
void SrData_Shutdown(void);

/* =========================================================================
 * 4. Animation + Jill rendering                    (owner: jill)
 * ========================================================================= */

/* Joint_move state (decomp player +0xBD/+0xBE/+0xBF/+0x8C). */
typedef struct
{
    uint8_t  motion;               /* attackAnim */
    uint8_t  frame;                /* next sequence slot */
    uint8_t  timing;               /* timing_control: hold count */
    uint8_t  blend;                /* blend steps left */
    int16_t  rot[SR_JOINTS][3];    /* current joint Euler angles (12-bit) */
    int32_t  root[3];              /* joint 0 translation, RE units */
    int16_t  disp[3];              /* root-motion displacement of the slot just applied */
    uint16_t jflags[SR_JOINTS];    /* 0x10 = joint driven elsewhere, Joint_move skips it */
} SrAnim;

extern SrAnim g_SrJillAnim; /* the one Jill pose; control drives it, jill draws it */

void SrAnim_Reset(SrAnim* a);
/* NewMotion as the decomp writes it inline: motion, frame=0, timing=0, blend=3. */
void SrAnim_NewMotion(SrAnim* a, int motion);
/* Exact Joint_move (0x0048b700). step = 0x400 (default) or 0x200 (aim sway).
 * Returns 1 when the motion wrapped this call. */
int SrAnim_JointMove(SrAnim* a, const SrBank* bank, int reverse, int step);
/* Sequence length of a motion (for "last frame" tests). */
int SrAnim_MotionLength(const SrBank* bank, int motion);

/* Bank selection = decomp jointMoveData0/1 vs animHeader/animBase. */
const SrBank* SrJill_BodyBank(void);
const SrBank* SrJill_WeaponBank(void); /* bank of the visible weapon (W10 when unarmed) */
/* Swaps joint 14 mesh + weapon bank (SyncWeaponModel's visual half). Falls back
 * to unarmed W10 if the EMW is missing. */
void SrJill_SetVisibleWeapon(int reWeaponId);
int  SrJill_VisibleWeapon(void);

/* Builds scaled draw meshes from g_SrJillEmd. Texture registration into the
 * hires pool (virtual slot SR_JILL_POOL_SLOT, zero VRAM) happens lazily on the
 * first SrJill_Draw because it needs the GL context. */
/* 301-303 are pc_menu_image's slots; 304-307 are SR's (Jill, three zombie skins). */
#define SR_JILL_POOL_SLOT 304
int SrJill_Init(void);

/* World position (SH Q12, +Y down) of a point given in joint-local RE units
 * for the CURRENT pose at the player's current position/yaw. Used for the
 * muzzle (joint 14) by the shot dispatcher and future casings. */
void SrJill_JointWorldPos(int joint, const int16_t localRe[3], int32_t outQ12[3]);

/* Hook H11: draws Jill instead of Harry's skeleton. ot = GsOT* (the active
 * ordering table, &g_OrderingTable0[g_ActiveBufferIdx]); arg2 = OT shift (1). */
void SrJill_Draw(void* ot, int arg2);

/* =========================================================================
 * 5. Player control: movement, guns, health, death (owner: control)
 * ========================================================================= */

/* Behaviour ids = decomp player behaviour byte. */
enum
{
    SR_BHV_IDLE       = 0x00,
    SR_BHV_WALK       = 0x01,
    SR_BHV_WALK_R     = 0x02,
    SR_BHV_WALK_L     = 0x03,
    SR_BHV_TURN_R     = 0x04,
    SR_BHV_TURN_L     = 0x05,
    SR_BHV_BACK_R     = 0x06,
    SR_BHV_BACK_L     = 0x07,
    SR_BHV_BACK       = 0x08,
    SR_BHV_RUN        = 0x0D,
    SR_BHV_GUN_RAISE  = 0x12,
    SR_BHV_GUN_HOLD   = 0x13,
    SR_BHV_GUN_FIRE   = 0x14,
    SR_BHV_GUN_DIR    = 0x15,
    SR_BHV_GUN_DIRREV = 0x16,
    SR_BHV_GUN_LOWER  = 0x17,
    SR_BHV_GUN_RELOAD = 0x18,
    SR_BHV_HURT       = 0x64,
    SR_BHV_KICK       = 0x65, /* SR-only: SH's finisher on a downed SH enemy */
    SR_BHV_PUPPET     = 0xF0  /* SR-only: SH script owns Harry, Jill mimics */
};

/* RE weapon ids (index into the Jill weapon path table). */
enum
{
    SR_WPN_NONE    = 0,
    SR_WPN_KNIFE   = 1,
    SR_WPN_BERETTA = 2,
    SR_WPN_SHOTGUN = 3,
    SR_WPN_PYTHON  = 4
};

typedef struct
{
    /* Behaviour FSM */
    uint8_t  behavior;
    uint8_t  phase;
    uint8_t  aimflags;     /* 0x40 neutral, 0x80 up, 0x20 down (weaponAimFlags) */
    uint8_t  aimLock;
    int16_t  aimTarget;    /* g_SysWork.npcs[] index, -1 none */
    int16_t  angle;        /* RE 12-bit yaw: authoritative while SR drives Harry */
    int16_t  speed;        /* RE units per tick along angle (signed) */
    uint8_t  moveBack;     /* translate at angle + 0x800 (back-step) */
    uint8_t  runStop;
    int16_t  idleTicks;
    uint32_t reTicks;
    uint8_t  puppet;       /* 1 = SH script owned Harry this frame (cutscene) */
    uint8_t  drove;        /* 1 = Sr_PlayerTick ran this frame (cleared each frame) */

    /* Health (RE scale, max 96). SH player->health mirrors hp*100/96. */
    int16_t  hp;
    int16_t  maxHp;
    uint8_t  poison;
    uint8_t  hurtPending;  /* damage taken in Player_ReceiveDamage, react next tick */

    /* Death (stages per recon_re1_gameplay 15; ui owns stage >= 3 presentation) */
    uint8_t  deathStage;   /* 0 alive, 1 falling, 2 white fade, 3 display, 4 title */
    uint8_t  deathFall;
    int16_t  deathCountdown;
    int32_t  deathFade;    /* stage 2 white fade 0..0x8000 */

    /* Shot queued by the fire frame, dispatched in Sr_CombatUpdate (hook H10)
     * after the draw, where SH dispatches its own hits. */
    uint8_t  shotPending;
    uint8_t  shotWeapon;   /* RE weapon id */
    int16_t  shotYaw;      /* SH Q12 yaw */
    int16_t  shotPitch;    /* SH convention: Q12_ANGLE(90) level, >90 up */

    /* Kick queued on the kick motion's hit frame, dispatched like a shot. */
    uint8_t  kickPending;
    int16_t  kickNpc;      /* g_SysWork.npcs[] index */
} SrPlayer;

extern SrPlayer g_SrPlayer;

void SrCtl_Reset(void);           /* new game / load: hp=96, idle, unarmed pose */
/* SyncWeaponModel (recon 4.5): after equip change/menu close -> idle, visible weapon. */
void SrCtl_SyncWeaponModel(void);
void SrCtl_GameplayTick(void);    /* one RE tick of gameplay (behaviour step) */
void SrCtl_SetHp(int hp);         /* clamps 0..max, mirrors SH health */
int  SrCtl_HealthStatus(void);    /* 3 fine, 2 fine-yellow, 1 caution, 0 danger, 4 poison */
int  SrCtl_IsDead(void);
int  SrCtl_IsAiming(void);        /* behaviour >= 0x12 (menus/status refuse to open) */

/* Hook H5: replaces Harry's locomotion+upper body in PlayerState_None/Combat/Idle.
 * Writes the SH motion contract (rotation.vy, g_Player_HeadingAngle,
 * D_800C4550, D_800C454C=0) from g_SrPlayer and pins Harry's hidden anim idle. */
void Sr_PlayerTick(struct _SubCharacter* player, struct _PlayerExtra* extra);
/* Hook H6: after Harry moved through collision (both control branches). Detects
 * script-owned frames (puppet) and keeps g_SrPlayer.angle in sync. */
void Sr_PlayerPostUpdate(struct _SubCharacter* player, struct _PlayerExtra* extra);
/* Hook H9: RE damage instead of SH flinch/grab/death. Returns 1 if handled. */
int Sr_ReceiveDamage(struct _SubCharacter* player, struct _PlayerExtra* extra);
/* Hook H10: replaces Player_CombatUpdate; dispatches queued RE shots through
 * SH's func_8008A0E4 so damage stays native. */
void Sr_CombatUpdate(struct _SubCharacter* player);

/* =========================================================================
 * 6. Items, inventory, status/box/station logic    (owner: items)
 * ========================================================================= */

/* RE item ids used by code (full table lives in items' sr_item_tables.c). */
enum
{
    SR_IT_NONE        = 0x00,
    SR_IT_KNIFE       = 0x01,
    SR_IT_BERETTA     = 0x02,
    SR_IT_SHOTGUN     = 0x03,
    SR_IT_PYTHON      = 0x04,
    SR_IT_CLIP        = 0x0B,
    SR_IT_SHELLS      = 0x0C,
    SR_IT_MAGNUM      = 0x0E,
    SR_IT_INK_RIBBON  = 0x2F,
    SR_IT_FAID_SPRAY  = 0x41,
    SR_IT_RED_HERB    = 0x43,
    SR_IT_GREEN_HERB  = 0x44,
    SR_IT_BLUE_HERB   = 0x45,
    SR_IT_MIX_GR      = 0x46
};

/* One carried or boxed item. shId != 0 marks a class-M item (SH key/puzzle
 * item that ALSO lives in SH items[] so door/script logic is untouched); reId
 * is then only an icon/model proxy. reId == 0 means empty. */
typedef struct
{
    uint8_t reId;
    uint8_t qty;
    uint8_t shId;  /* e_InvItemId or 0 */
    uint8_t flags; /* reserved, 0 */
} SrSlot;

typedef struct
{
    SrSlot   slot[SR_INV_SLOTS];
    uint8_t  used;          /* slots 0..used-1 filled, packed, no holes */
    int8_t   equipped;      /* slot index or -1 */
    SrSlot   box[SR_BOX_SLOTS];
    uint32_t examined;      /* RE examine-flag bits (unknown names until CHECKed) */
    uint32_t ribbonLocBits; /* e_SaveLocationId already granted a ribbon pickup */
    uint16_t saveCounter;   /* typewriter row counter (JILL NN) */
} SrInventory;

extern SrInventory g_SrInv;

void SrItems_NewGame(void);
int  SrItems_CanAdd(int reId, int qty);
int  SrItems_Add(SrSlot s);       /* inventory, else box with a notice; 0 only if both full */
void SrItems_RemoveSlot(int k);
int  SrItems_Find(int reId);      /* slot or -1 */
/* For control's gun FSM: */
int  SrItems_EquippedReWeapon(void); /* SR_WPN_* of the equipped slot, 0 if none */
int  SrItems_EquippedQty(void);
void SrItems_EquippedQtyDec(void);
int  SrItems_HasAmmoFor(int reWeaponId);
int  SrItems_ReloadEquipped(void);   /* fire_consume_ammo_stack; 1 if anything loaded */
/* Display metadata for ui: */
const char* SrItems_SlotName(const SrSlot* s);  /* honours unknown-name rule */
const char* SrItems_SlotDesc(const SrSlot* s);  /* CHECK text, '\n' line breaks */
int         SrItems_SlotIcon(const SrSlot* s, int* outSheet); /* icon row; sheet 0 ITEM_ALL, 1 ITEM_MIX; -1 none */
int         SrItems_SlotShowsQty(const SrSlot* s);
const char* SrItems_IvmFile(const SrSlot* s);   /* "Item_m2/I00V.IVM" or NULL */

/* Menu state the logic owns and ui draws (recon_re1_gameplay 8, 12, 14). */
enum
{
    SR_PROMPT_NONE = 0,
    SR_PROMPT_TAKE = 1,      /* "Will you take the X?" */
    SR_PROMPT_NOTICE = 2,    /* any key dismisses */
    SR_PROMPT_MIX = 3,       /* "Will you mix the herbs?" */
    SR_PROMPT_MOVE = 4,      /* "Will you move the items?" */
    SR_PROMPT_KEYUSED = 5,
    SR_PROMPT_DISCARD = 6,
    SR_PROMPT_RIBBON = 7,    /* "Will you use the INK RIBBON?" */
    SR_PROMPT_NORIBBON = 8,
    SR_PROMPT_STATION = 9    /* SR-only: save point choice TYPEWRITER / ITEM BOX */
};

typedef struct
{
    /* status screen */
    uint8_t statusOpen;
    int8_t  selected;      /* -4..-1 tabs (MAP FILE RADIO EXIT), 0..7 slots */
    int8_t  combineFrom;
    uint8_t actionMenu, actionOption, actionDelay, actionClosing;
    uint8_t cursorBlink;
    int32_t fade;          /* 0..0x7FFF black overlay */
    uint8_t fadeMode;      /* 0 none, 1 fade-in, 2 fade-out, 3 fade back to game */
    uint8_t menuClosing;
    int16_t ecgSweep, ecgSecondary;
    uint8_t ecgWave, ecgOldWave;
    int16_t healSweep;
    uint8_t healCures;     /* heal sweep colour: 0 green, 1 white (also cured), 2 blue */
    /* item box */
    uint8_t boxOpen, boxState, boxSelected;
    int8_t  boxSlide, boxDir;
    uint8_t repeatTimer, repeatMask, continueScroll;
    /* prompts (text runs in ui's message engine) */
    uint8_t promptKind;
    int8_t  promptA, promptB;
    /* item viewer (CHECK and pickup) */
    uint8_t viewerMode;    /* 0 none, 1 CHECK, 2 pickup */
    uint8_t viewerStep;    /* 0..64 intro, 64 = shown */
    uint8_t viewerExit;
    SrSlot  viewerSlot;
    /* save-point station + typewriter (8-row screen is M4; M3 hands to SH save) */
    uint8_t stationOpen, stationChoice;
    uint8_t saveState;
    int8_t  saveSlot;
    uint8_t saveChoice, saveDelay, saveBlink, saveBlinkTimer, saveReveal, saveRevealTimer;
    int32_t saveFade;
    int16_t saveRows[8];
} SrMenu;

extern SrMenu g_SrMenu;

int  SrItems_MenuOpen(void);    /* status/box/viewer/prompt/station/typewriter up -> freeze */
void SrItems_ToggleStatus(void);
void SrItems_MenuTick(void);    /* one RE tick of the menu branch (recon 1 steps 3-6) */

/* Hook H13: Event_ItemTake replacement (after the rando remap). Owns the
 * pickup flow on g_SysWork.sysStateSteps[1]; returns 1 (always, when active). */
int  Sr_ItemTake(int32_t itemId, int32_t itemCount, int32_t eventFlagIdx, int32_t mapMsgIdx);
/* Hook H14: Inventory_AddSpecialItem funnel. Returns 1 when SR consumed the
 * item (class C: RE only), 0 to let the vanilla SH append run (class M/S). */
int  Sr_OnShItemAdded(uint8_t shId, uint8_t count);
/* Hook H15: Player_ItemRemove consumed a class-M item -> drop its RE slot. */
void Sr_OnShItemRemoved(uint8_t shId, uint8_t count);
/* Hook H16: save point (SysState_SaveMenu step 0). Returns 1 while SR owns the
 * frame; 0 to let the vanilla save screen proceed (ribbon already spent). */
int  Sr_SavePointUpdate(void);
/* SaveScreen_SaveGame step 0: 1 = this write may proceed. Under SR a save
 * needs a typewriter ribbon (or is a dev/NextFear save); 0 bounces it. */
int  Sr_SaveAllowed(void);
/* The memcard write completed: the ribbon owed for it is spent now (RE1
 * STATE_PERFORM_SAVE), so a cancelled or failed save costs nothing. */
void Sr_SaveCommitted(void);
/* Back in gameplay: any typewriter session is over, an unspent ribbon stays. */
void Sr_SaveSessionEnd(void);

/* Persistence (hook H18). key = "mc<dev>_<file>_<elem>" or "qs<slot>". */
void Sr_StateSave(const char* key);
int  Sr_StateLoad(const char* key); /* 0 = no matching record (fingerprint) -> caller runs Sr_DeriveFromSh */
void Sr_DeriveFromSh(void);         /* rebuild RE state from SH items[] (vanilla save, or SR record missing) */
void Sr_OnAutosave(void);           /* live -> autosave twin */
void Sr_OnContinue(void);           /* twin -> live */
/* R9: around the memcard write, put the RE items into SH items[] (SH ids and
 * counts, equipped gun) so vanilla can use the save; Undo restores the live
 * SR-shaped items[]. Undo is a no-op when nothing is armed. */
void Sr_SaveWriteBack(void);
void Sr_SaveWriteBackUndo(void);

/* =========================================================================
 * 7. UI: GL overlay, message engine, death/title   (owner: ui)
 * ========================================================================= */

enum
{
    SR_MSG_IDLE = 0,
    SR_MSG_BUSY = 1,
    SR_MSG_YES  = 2,
    SR_MSG_NO   = 3,
    SR_MSG_DONE = 4   /* non-question message dismissed */
};

/* Starts a message in the RE font at (48,186). ascii: '\n' newline, '\f' page
 * break (waits for a press), "\\i" = item name in green (itemName). yesNo adds
 * the "Yes  No" chooser. Replaces any running message. */
void SrUi_MsgText(const char* ascii, const char* itemName, int yesNo);
/* Same engine, two custom options instead of "Yes  No" (SR-only station
 * chooser "ITEM BOX / TYPEWRITER"). opt0 -> SR_MSG_YES, opt1 -> SR_MSG_NO,
 * cancel -> SR_MSG_NO. */
void SrUi_MsgChoice(const char* ascii, const char* opt0, const char* opt1);
int  SrUi_MsgStep(void);   /* per RE tick; returns SR_MSG_*; reads g_SrPad */
int  SrUi_MsgActive(void);
void SrUi_MsgClose(void);

/* Per-RE-tick ui animation (title/death display machines). */
void SrUi_Tick(void);
/* Control calls this when the death fall finishes (stage 2 -> 3). */
void SrUi_DeathBegin(void);
/* Hook H20: SysState_GameOver_Update. Returns 1 while SR owns game over. */
int  Sr_GameOverUpdate(void);
/* Hook H21: GameState_MainMenu_Update. Returns 1 while the RE title splash
 * owns the frame. */
int  Sr_TitleUpdate(void);
/* What the RE title asked SH's main menu to preselect: 0 none, 1 NEW GAME, 2 LOAD GAME. */
extern int g_SrTitleRequest;

/* Hook H19: GL overlay entry, called from DbgOverlay_Render (post-capture,
 * GL thread). Checks Sr_Active itself; draws at native 320x240 scaled
 * uniformly into the 4:3 picture rect. Never issues OT prims. */
void SrUi_Draw(void);

/* =========================================================================
 * 8. Audio                                         (owner: audio)
 * ========================================================================= */

typedef enum
{
    SR_SFX_CURSOR = 0,
    SR_SFX_CANCEL,
    SR_SFX_DECIDE,
    SR_SFX_HANDGUN,
    SR_SFX_RELOAD,
    SR_SFX_MAGAZINE,
    SR_SFX_SHOTGUN,
    SR_SFX_PUMP,
    SR_SFX_BOX_OPEN,
    SR_SFX_BOX_SCROLL,
    SR_SFX_STEP_A,
    SR_SFX_STEP_B,
    SR_SFX_TYPE_A,
    SR_SFX_TYPE_B,
    SR_SFX_CASE_LAND,
    SR_SFX_SHELL_LAND,
    SR_SFX_SHELL_RELOAD,
    SR_SFX_DEATH,
    SR_SFX_BODY_THUD,
    SR_SFX_TITLE,
    SR_SFX_DRY_FIRE,
    SR_SFX_Z_THUD,     /* zombie Snd_em 0..9 (Z bank group 0) */
    SR_SFX_Z_STEP_L,
    SR_SFX_Z_STEP_R,
    SR_SFX_Z_BITE,
    SR_SFX_Z_ROAR,
    SR_SFX_Z_MOAN,
    SR_SFX_Z_HEAD,
    SR_SFX_Z_MOAN_HIT,
    SR_SFX_COUNT
} SrSfx;

int  SrAudio_Init(void);   /* arms the SR mixer; the device opens on the first RE sound (failure = silent) */
void SrAudio_Shutdown(void);
void SrAudio_Play(SrSfx id);
void SrAudio_PlayGain(SrSfx id, float gain);
/* RE BGM: loops the whole file from sample 0 (RE1 PC behaviour). name = "bgm_00". */
void SrAudio_PlayBgm(const char* re1Name, int loop);
void SrAudio_StopBgm(int fadeMs);
void SrAudio_SetPaused(int paused);
/* Hook H22: top of Sd_PlaySfx. Returns 1 to swallow an SH sound (Harry's
 * voice/footsteps/gun) that RE replaces. */
int  SrAudio_ShSfxFilter(uint16_t sfxId);
/* Footstep ids are shared with NPCs, so they are muted only while this scope
 * is open; the integrator brackets Harry's only footstep site (func_8007B924). */
void SrAudio_SetHarrySfxScope(int on);

/* =========================================================================
 * 9. RE zombies                                    (owner: enemy, sr_zombie.c)
 * ========================================================================= */

extern int g_SrCfgZombies; /* sr_zombies, default 3 per room; 0 = none */
extern int g_SrCfgDemo;    /* sr_demo, default 1: New Game starts the Otherworld hospital demo */

int  SrZombie_Init(void);        /* EM1100 (+ EM1101/EM1111); 0 = zombies off, SR stays on */
void SrZombie_Reset(void);       /* new game / load: no instances, rooms forgotten */
void SrZombie_Tick(void);        /* one RE tick of every zombie (and Jill's grabbed half) */
void SrZombie_Frame(void);       /* per gameplay frame: room spawns, SH collision, slot upkeep */
int  SrZombie_JillHeld(void);    /* a zombie has Jill: her own controls are off */
int  SrZombie_IsZombieNpc(int npcIdx);
/* After a shot dispatch: every zombie slot SH's ray marked (attackReceived)
 * takes RE damage for this weapon and aim. */
void SrZombie_AfterShot(int reWeapon, int aimflags);
void SrZombie_DrawAll(void);     /* world character pass, next to the player */
int  SrZombie_JillKickStep(int restart, int* frame); /* -1 no model, 1 wrapped, else 0 */
int  SrZombie_ConsoleCmd(const char* args, char* out, int outSize);

/* Demo (sr_demo): New Game lands in Room 302 of the Otherworld hospital. */
int  Sr_DemoActive(void);
int  Sr_DemoMapName(char* out, int outSize); /* 1 and the map to boot when the demo owns New Game */
void Sr_DemoGear(void);                      /* after the auto-equip: RE loadout */
int  Sr_DemoSpawnPoint(void);                /* mapPoints index for the New Game spawn, -1 = vanilla */
void Sr_PlayBootLogo(void);                  /* RE1 Capcom logo after the warning screen */

#ifdef __cplusplus
}
#endif

#endif /* SR_H */
