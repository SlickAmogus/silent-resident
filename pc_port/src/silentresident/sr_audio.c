/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident audio: RE1's own Sound/<name>.wav files, read at runtime from the
 * user's RE1 copy and played through one private SDL device, plus the filter
 * that keeps Harry's body sounds out of SH's mixer.
 *
 * Why a private device and not the SH SPU: RE1 plays its SFX non-positional at
 * fixed bank volume (SoundSystem.cpp Play3DSnd 0x0047f9c0 pans only bank 4), and
 * its BGM is 8-bit unsigned 22050 Hz PCM that neither the SPU's VAB path nor
 * PcUiSound (S16 only, one SDL device per sound) can take. XaWav_Load is not
 * reused either: it resamples everything to 37800 Hz for the XA FIFO.
 * Upgrade path if the device cannot open (WASAPI exclusive): a host-mix hook in
 * PsyCross (recon_sh_camera_audio D2), not this file.
 *
 * Threading: the cache and every API run on the game thread; the SDL callback
 * only reads voices/BGM channels, which are changed under SDL_LockAudioDevice.
 * Cached SrWav slots live in a fixed array and are never moved or freed before
 * the device is closed, so a voice's wav pointer stays valid in the callback. */

#include "game.h"
#include "bodyprog/sound/sfx_id_enum.h"
#include "sh_log.h"

#include <SDL.h>
#include <stdlib.h>
#include <string.h>

#include "sr.h"

#define SR_AUD_RATE   44100
#define SR_AUD_VOICES 16
#define SR_AUD_BGM    3    /* RE1 rooms load up to 3 BGM channels (bgm_load_and_start 0x0047f200) */
#define SR_AUD_CACHE  96   /* distinct wavs; the 21-entry SFX table + weapon variants + BGM leave headroom */
#define SR_AUD_BLOCK  256  /* inner mix block (frames) so the int32 accumulator stays on the stack */
#define SR_AUD_FADE_ONE 65536
/* Track switches in RE1 stop the old bank dead (setSndStop); a few ms of fade
 * keeps that hard cut without the DC click a mid-waveform stop produces. */
#define SR_AUD_SWITCH_FADE_MS 30

typedef struct
{
    char     name[24];
    int16_t* pcm;    /* interleaved, ch channels */
    uint32_t frames;
    uint32_t rate;
    uint8_t  ch;
    uint8_t  failed; /* missing/unsupported: remembered so a hot path never re-reads the disk */
} SrWav;

typedef struct
{
    const SrWav* wav;   /* NULL = free */
    uint64_t     pos;   /* Q16 source frames */
    uint32_t     step;  /* Q16 source frames per output frame */
    int32_t      gain;  /* Q12, SE option volume already applied */
    uint32_t     serial;
} SrVoice;

typedef struct
{
    const SrWav* wav;
    uint64_t     pos;
    uint32_t     step;
    uint8_t      loop;
    uint8_t      stopping;
    int32_t      fade;     /* Q16 1.0 = full */
    int32_t      fadeStep; /* per output frame while stopping */
} SrBgmCh;

static SDL_AudioDeviceID s_dev;
static int               s_armed;    /* SrAudio_Init ran with SR active */
static int               s_openTried;
static int               s_ownsAudioSubsystem;
static int               s_cacheFullLogged;
static SrWav             s_cache[SR_AUD_CACHE];
static int               s_cacheCount;
static SrVoice           s_voice[SR_AUD_VOICES];
static SrBgmCh           s_bgm[SR_AUD_BGM];
static uint32_t          s_serial;
static int               s_bgmPaused;
static int               s_harryScope;

/* ------------------------------------------------------------------------
 * Name table (recon_re1_gameplay 17, Resident Duke tools/audio_assets.py).
 * The RE1 sources: Jill bank slots (SoundSystem.cpp), weapon banks
 * (SoundApi.cpp g_st2/g_st3: slot 7 fire, 5 magazine, 9 click, 10 casing,
 * 11 pump), typewriter/cancel (g_st11 slots 13-15), title (g_st12 slot 0).
 * ------------------------------------------------------------------------ */
static const char* const s_sfxName[SR_SFX_COUNT] = {
    "cursor",   /* SR_SFX_CURSOR */
    "cancel",   /* SR_SFX_CANCEL */
    "decide",   /* SR_SFX_DECIDE */
    "gun01",    /* SR_SFX_HANDGUN      g_st2[7] */
    "gun02",    /* SR_SFX_RELOAD       g_st2[9] */
    "gun04",    /* SR_SFX_MAGAZINE     g_st2[5] */
    "shot01",   /* SR_SFX_SHOTGUN      g_st3[7] */
    "shot03",   /* SR_SFX_PUMP         g_st3[11] */
    "item02",   /* SR_SFX_BOX_OPEN */
    "item01",   /* SR_SFX_BOX_SCROLL */
    "ft_lina",  /* SR_SFX_STEP_A */
    "ft_linb",  /* SR_SFX_STEP_B */
    "type01",   /* SR_SFX_TYPE_A       g_st11[14] */
    "type02",   /* SR_SFX_TYPE_B       g_st11[15] */
    "gun03",    /* SR_SFX_CASE_LAND    g_st2[10] */
    "shot02",   /* SR_SFX_SHELL_LAND   g_st3[10] */
    "shot04",   /* SR_SFX_SHELL_RELOAD g_st3[9] */
    "jill04",   /* SR_SFX_DEATH */
    "taore_st", /* SR_SFX_BODY_THUD */
    "evil01",   /* SR_SFX_TITLE        g_st12[0] */
    "gun02",    /* SR_SFX_DRY_FIRE: Beretta default, see SrAudio_DryFireName */
    "z_taore",  /* SR_SFX_Z_THUD       Snd_em(0) */
    "z_ftl",    /* SR_SFX_Z_STEP_L     Snd_em(1) */
    "z_ftr",    /* SR_SFX_Z_STEP_R     Snd_em(2) */
    "z_kamu",   /* SR_SFX_Z_BITE       Snd_em(3) */
    "z_osou",   /* SR_SFX_Z_ROAR       Snd_em(4) */
    "z_unarua", /* SR_SFX_Z_MOAN       Snd_em(5) */
    "z_head",   /* SR_SFX_Z_HEAD       Snd_em(6) */
    "z_unarub", /* SR_SFX_Z_MOAN_HIT   Snd_em(9) */
};

_Static_assert(sizeof(s_sfxName) / sizeof(s_sfxName[0]) == SR_SFX_COUNT, "SrSfx name table out of sync with sr.h");

/* RE1 player_behavior_13 (PlayerAnimations.cpp:4563) plays Play3DSnd(1, 9) on an
 * empty trigger pull. Bank 1 slot 9 is whatever LoadSoundBank(weaponId)
 * (0x0047ed30) put there, so the click belongs to the equipped weapon. */
static const char* SrAudio_DryFireName(void)
{
    switch (SrItems_EquippedReWeapon())
    {
        case SR_WPN_SHOTGUN:
            return "shot04"; /* g_st3[9] */
        case SR_WPN_PYTHON:
        case SR_WPN_PYTHON + 1: /* RE weapon 5 shares the magnum bank (g_SoundBanksTable[5] = g_st4) */
            return "magnum02"; /* g_st4[9] */
        default:
            return "gun02"; /* g_st2[9] */
    }
}

/* ------------------------------------------------------------------------
 * SH sounds RE replaces (hook H22, top of Sd_PlaySfx sd_call.c:476).
 *
 * ALWAYS: ids only Harry's own body or his own SH weapons ever produce.
 * HARRY_SCOPE: ids SH also plays for NPCs (Player_FootstepSfxGet is called by
 * cheryl/cybil/kaufmann/dahlia/alessa/lisa/bloody_lisa/monster_cybil.c), so they
 * are only swallowed while the integrator marks Harry's own footstep code as
 * running; muting them globally would silence every NPC's feet. In practice
 * H5 already skips Harry's footstep code (func_8007B924) on SR control frames;
 * the scope covers the puppet frames where SH's script walks him.
 * ------------------------------------------------------------------------ */
enum
{
    SR_MUTE_ALWAYS      = 0,
    SR_MUTE_HARRY_SCOPE = 1
};

typedef struct
{
    uint16_t    id;
    uint8_t     when;
    const char* why;
} SrShMute;

static const SrShMute s_shMute[] = {
    /* Chainsaw / rock drill motor loops: func_8008B474 (0x8008B474,
     * bodyprog_combat_8008A058.c:1237) driven by the player's weapon motor
     * state (game_sys_states.c:737-754), and attackSfx rows of Harry's weapon
     * table D_800AFBF4 (item_screens_3.c:1076). Harry weapons only. */
    { Sfx_Unk1300, SR_MUTE_ALWAYS, "Harry weapon motor" },
    { Sfx_Unk1301, SR_MUTE_ALWAYS, "Harry weapon motor/attack" },
    { Sfx_Unk1302, SR_MUTE_ALWAYS, "Harry weapon motor" },
    { Sfx_Unk1303, SR_MUTE_ALWAYS, "Harry weapon motor/attack" },
    /* Harry melee impact (func_8008B664 0x8008B664 case 8/9) and anim-timed cue
     * (func_80071620, player_control.c:799). */
    { Sfx_Unk1316, SR_MUTE_ALWAYS, "Harry melee impact" },
    /* Harry's voice. sd_call.c Sd_IsPlayerVoiceSfx (PC) documents that each of
     * these owns its VAB tone outright, so no world sound is lost. */
    { Sfx_Unk1317, SR_MUTE_ALWAYS, "Harry landing grunt" },
    { Sfx_Unk1318, SR_MUTE_ALWAYS, "Harry death scream (early)" },
    { Sfx_Unk1319, SR_MUTE_ALWAYS, "Harry death scream (late)" },
    { Sfx_HarryHeavyBreath, SR_MUTE_ALWAYS, "Harry low-HP breathing" },
    { Sfx_Unk1326, SR_MUTE_ALWAYS, "Harry hurt cry" },
    { Sfx_Unk1327, SR_MUTE_ALWAYS, "Harry hurt cry (attack class 2)" },
    { Sfx_Unk1328, SR_MUTE_ALWAYS, "Harry hurt cry (attack class 4)" },
    { Sfx_Unk1329, SR_MUTE_ALWAYS, "Harry hurt cry (attack class 5)" },
    /* Footsteps by ground type, Player_FootstepSfxGet (0x8007FDE0,
     * player_control.c:12345). Shared with NPCs, hence scoped. */
    { Sfx_FootstepConcrete, SR_MUTE_HARRY_SCOPE, "footstep concrete" },
    { Sfx_FootstepGrass, SR_MUTE_HARRY_SCOPE, "footstep grass" },
    { Sfx_Unk1313, SR_MUTE_HARRY_SCOPE, "footstep 1313" },
    { Sfx_Unk1330, SR_MUTE_HARRY_SCOPE, "footstep 1330" },
    { Sfx_Unk1331, SR_MUTE_HARRY_SCOPE, "footstep 1331" },
    { Sfx_FootstepMetal, SR_MUTE_HARRY_SCOPE, "footstep metal" },
    { Sfx_Unk1388, SR_MUTE_HARRY_SCOPE, "footstep 1388" },
    { Sfx_Unk1389, SR_MUTE_HARRY_SCOPE, "footstep 1389" },
    { Sfx_Unk1543, SR_MUTE_HARRY_SCOPE, "footstep 1543" },
    { Sfx_Unk1557, SR_MUTE_HARRY_SCOPE, "footstep 1557" },
};

/* ------------------------------------------------------------------------
 * WAV parsing (strict RIFF PCM; bytes read little-endian explicitly)
 * ------------------------------------------------------------------------ */
static uint32_t SrAud_Rd16(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t SrAud_Rd32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Refuses anything unexpected with a log line: a wrong guess about a chunk is
 * inaudible as an error and audible as noise. A short final data chunk is
 * tolerated (clipped to the file) because truncated rips still play cleanly. */
static int SrAudio_ParseWav(const uint8_t* d, size_t size, const char* tag, SrWav* w)
{
    size_t         off;
    uint32_t       fmtTag = 0, ch = 0, rate = 0, bits = 0, dataLen = 0, frameBytes, i, n;
    const uint8_t* data = NULL;
    int            haveFmt = 0;

    if (size < 12 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WAVE", 4) != 0)
    {
        SH_DBG("[SR] audio: %s is not RIFF/WAVE", tag);
        return 0;
    }
    for (off = 12; off + 8 <= size;)
    {
        uint32_t len  = SrAud_Rd32(d + off + 4);
        size_t   body = off + 8;

        if ((size_t)len > size - body)
        {
            if (memcmp(d + off, "data", 4) != 0)
                break;
            len = (uint32_t)(size - body);
        }
        if (memcmp(d + off, "fmt ", 4) == 0 && len >= 16)
        {
            fmtTag  = SrAud_Rd16(d + body);
            ch      = SrAud_Rd16(d + body + 2);
            rate    = SrAud_Rd32(d + body + 4);
            bits    = SrAud_Rd16(d + body + 14);
            haveFmt = 1;
            /* WAVE_FORMAT_EXTENSIBLE: the real tag is the sub-format GUID's first word. */
            if (fmtTag == 0xFFFE && len >= 26)
                fmtTag = SrAud_Rd16(d + body + 24);
        }
        else if (memcmp(d + off, "data", 4) == 0 && !data)
        {
            data    = d + body;
            dataLen = len;
        }
        off = body + len + (len & 1);
    }
    if (!haveFmt || !data || fmtTag != 1 || (ch != 1 && ch != 2) || (bits != 8 && bits != 16) ||
        rate < 4000 || rate > 192000)
    {
        SH_DBG("[SR] audio: %s unsupported (fmt=%d tag=%u ch=%u rate=%u bits=%u); needs PCM U8/S16 mono/stereo",
               tag, haveFmt, fmtTag, ch, rate, bits);
        return 0;
    }
    frameBytes = ch * (bits / 8);
    n          = dataLen / frameBytes;
    if (n == 0)
    {
        SH_DBG("[SR] audio: %s has no sample frames", tag);
        return 0;
    }
    w->pcm = (int16_t*)malloc((size_t)n * ch * sizeof(int16_t));
    if (!w->pcm)
        return 0;
    if (bits == 8)
    {
        for (i = 0; i < n * ch; i++)
            w->pcm[i] = (int16_t)(((int)data[i] - 128) * 256);
    }
    else
    {
        for (i = 0; i < n * ch; i++)
            w->pcm[i] = (int16_t)SrAud_Rd16(data + (size_t)i * 2);
    }
    w->frames = n;
    w->rate   = rate;
    w->ch     = (uint8_t)ch;
    return 1;
}

/* Lazy cache by RE1 name ("gun01"), case-insensitive like the RE1 tables
 * ("Gun01") against the lowercase GOG files. Game thread only. */
static const SrWav* SrAudio_Get(const char* name)
{
    SrWav*   w;
    char     rel[64];
    uint8_t* d;
    size_t   sz = 0;
    int      i;

    if (!name || !name[0] || strlen(name) >= sizeof(s_cache[0].name))
        return NULL;
    for (i = 0; i < s_cacheCount; i++)
    {
        if (SDL_strcasecmp(s_cache[i].name, name) == 0)
            return s_cache[i].failed ? NULL : &s_cache[i];
    }
    if (s_cacheCount >= SR_AUD_CACHE)
    {
        if (!s_cacheFullLogged)
            SH_DBG("[SR] audio: wav cache full (%d), '%s' not loaded", SR_AUD_CACHE, name);
        s_cacheFullLogged = 1;
        return NULL;
    }
    w = &s_cache[s_cacheCount];
    memset(w, 0, sizeof(*w));
    strcpy(w->name, name);
    snprintf(rel, sizeof(rel), "Sound/%s.wav", name);
    d = SrData_Slurp(rel, &sz);
    if (!d)
    {
        SH_DBG("[SR] audio: %s missing under the RE1 path", rel);
        w->failed = 1;
    }
    else if (!SrAudio_ParseWav(d, sz, rel, w))
    {
        w->failed = 1;
    }
    else if (g_SrCfgDebug)
    {
        SH_DBG("[SR] audio: loaded %s (%u Hz, %u ch, %u frames)", rel, w->rate, w->ch, w->frames);
    }
    free(d);
    s_cacheCount++;
    return w->failed ? NULL : w;
}

static uint32_t SrAudio_Step(const SrWav* w)
{
    return (uint32_t)(((uint64_t)w->rate << 16) / SR_AUD_RATE);
}

/* ------------------------------------------------------------------------
 * Mixer (audio thread)
 * ------------------------------------------------------------------------ */

/* Linear interpolation between frame i and the next; the next frame of a
 * looping track is frame 0 so the seam does not click. */
static void SrAudio_Fetch(const SrWav* w, uint64_t pos, int loop, int32_t* l, int32_t* r)
{
    uint32_t i = (uint32_t)(pos >> 16);
    uint32_t j = i + 1;
    int64_t  f = (int64_t)(pos & 0xFFFF);

    if (j >= w->frames)
        j = loop ? 0 : i;
    if (w->ch == 1)
    {
        int32_t a = w->pcm[i], b = w->pcm[j];
        *l = *r = a + (int32_t)(((int64_t)(b - a) * f) >> 16);
    }
    else
    {
        int32_t al = w->pcm[i * 2], bl = w->pcm[j * 2];
        int32_t ar = w->pcm[i * 2 + 1], br = w->pcm[j * 2 + 1];
        *l = al + (int32_t)(((int64_t)(bl - al) * f) >> 16);
        *r = ar + (int32_t)(((int64_t)(br - ar) * f) >> 16);
    }
}

/* SH's BGM option, the same byte Sd_SetVolume receives as globalVolumeBgm_D
 * (options.c:2415, settings_reset.c:18; 0..128, applied >>7 in Sd_SetVolBgm
 * 0x80047808). gSDVolConfig itself is static to sd_call.c on PC. Read live so
 * moving the slider while RE music plays is heard at once. */
static int32_t SrAudio_VolBgm(void)
{
    int32_t v = *(volatile u8*)&g_GameWork.config.volumeBgm;
    return v > 128 ? 128 : v;
}

static int32_t SrAudio_VolSe(void)
{
    int32_t v = *(volatile u8*)&g_GameWork.config.volumeSe;
    return v > 128 ? 128 : v;
}

static void SDLCALL SrAudio_Callback(void* userdata, Uint8* stream, int len)
{
    int16_t* out    = (int16_t*)stream;
    int      frames = len / 4;
    int32_t  bgmVol = SrAudio_VolBgm();

    (void)userdata;
    while (frames > 0)
    {
        int32_t acc[SR_AUD_BLOCK * 2];
        int     n = frames < SR_AUD_BLOCK ? frames : SR_AUD_BLOCK;
        int     v, k;

        memset(acc, 0, sizeof(int32_t) * 2 * (size_t)n);
        for (v = 0; v < SR_AUD_VOICES; v++)
        {
            SrVoice* vo = &s_voice[v];
            for (k = 0; k < n && vo->wav; k++)
            {
                int32_t l, r;
                if ((vo->pos >> 16) >= vo->wav->frames)
                {
                    vo->wav = NULL;
                    break;
                }
                SrAudio_Fetch(vo->wav, vo->pos, 0, &l, &r);
                acc[k * 2] += (l * vo->gain) >> 12;
                acc[k * 2 + 1] += (r * vo->gain) >> 12;
                vo->pos += vo->step;
            }
        }
        for (v = 0; v < SR_AUD_BGM; v++)
        {
            SrBgmCh* ch = &s_bgm[v];
            if (!ch->wav)
                continue;
            if (s_bgmPaused)
            {
                /* A fade cannot be heard while paused; finish it now so a stop
                 * issued during a menu does not resume as a fade on unpause. */
                if (ch->stopping)
                    ch->wav = NULL;
                continue;
            }
            for (k = 0; k < n && ch->wav; k++)
            {
                int32_t  l, r;
                uint64_t end = (uint64_t)ch->wav->frames << 16;
                int64_t  g;
                if (ch->pos >= end)
                {
                    if (!ch->loop)
                    {
                        ch->wav = NULL;
                        break;
                    }
                    /* RE1 SoundSystem.cpp:657 (DSBPLAY_LOOPING): the whole file
                     * again from sample 0, there are no loop points. */
                    ch->pos %= end;
                }
                if (ch->stopping)
                {
                    ch->fade -= ch->fadeStep;
                    if (ch->fade <= 0)
                    {
                        ch->wav = NULL;
                        break;
                    }
                }
                SrAudio_Fetch(ch->wav, ch->pos, ch->loop, &l, &r);
                g = (int64_t)ch->fade * bgmVol; /* Q16 * 0..128 -> >>23 */
                acc[k * 2] += (int32_t)(((int64_t)l * g) >> 23);
                acc[k * 2 + 1] += (int32_t)(((int64_t)r * g) >> 23);
                ch->pos += ch->step;
            }
        }
        /* Saturating store: 16 voices of hot RE1 gunshots plus BGM can exceed
         * int16, and wrap-around would be a loud crackle instead of a clip. */
        for (k = 0; k < n * 2; k++)
        {
            int32_t s = acc[k];
            out[k] = (int16_t)(s > 32767 ? 32767 : (s < -32768 ? -32768 : s));
        }
        out += n * 2;
        frames -= n;
    }
}

/* ------------------------------------------------------------------------
 * Public API (sr.h section 8)
 * ------------------------------------------------------------------------ */

/* The device opens on the first RE sound, not in Sr_Init: Sr_Init runs before
 * the game's SdInit -> SpuInit (first MainLoop frames), and an SR device holding
 * the endpoint first would push PsyCross out of audio_mode=exclusive. */
static int SrAudio_Open(void)
{
    SDL_AudioSpec want, have;

    if (s_dev)
        return 1;
    if (!SDL_WasInit(SDL_INIT_AUDIO))
    {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
        {
            SH_DBG("[SR] audio: SDL audio init failed (%s); RE sounds stay silent", SDL_GetError());
            return 0;
        }
        s_ownsAudioSubsystem = 1;
    }
    memset(&want, 0, sizeof(want));
    want.freq     = SR_AUD_RATE;
    want.format   = AUDIO_S16SYS;
    want.channels = 2;
    want.samples  = 512; /* ~12 ms: gunshots must land on the muzzle-flash frame */
    want.callback = SrAudio_Callback;
    /* allowed_changes = 0: SDL converts to the hardware format, so the mixer
     * always runs at exactly 44100 S16 stereo. */
    s_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!s_dev)
    {
        /* Typically audio_mode = exclusive (WASAPI) owning the endpoint. Running
         * silent beats failing the boot; every call below stays a no-op. */
        SH_DBG("[SR] audio: SDL_OpenAudioDevice failed (%s); RE sounds stay silent", SDL_GetError());
        if (s_ownsAudioSubsystem)
        {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            s_ownsAudioSubsystem = 0;
        }
        return 0;
    }
    memset(s_voice, 0, sizeof(s_voice));
    memset(s_bgm, 0, sizeof(s_bgm));
    s_bgmPaused = 0;
    SDL_PauseAudioDevice(s_dev, 0);
    SH_DBG("[SR] audio: device %u open (%d Hz, %d ch, %d frames)", (unsigned)s_dev, have.freq, have.channels,
           have.samples);
    return 1;
}

static int SrAudio_Ready(void)
{
    if (s_dev)
        return 1;
    if (!s_armed || s_openTried)
        return 0;
    s_openTried = 1;
    return SrAudio_Open();
}

int SrAudio_Init(void)
{
    /* Design 5: with silentresident = 0 nothing SR-side may exist, not even an idle device. */
    if (!g_SrCfgEnabled)
        return 0;
    s_armed     = 1;
    s_openTried = 0;
    return 1;
}

void SrAudio_Shutdown(void)
{
    int i;

    if (s_dev)
    {
        /* Close first: after this the callback can no longer touch the cache. */
        SDL_CloseAudioDevice(s_dev);
        s_dev = 0;
    }
    for (i = 0; i < s_cacheCount; i++)
        free(s_cache[i].pcm);
    memset(s_cache, 0, sizeof(s_cache));
    s_cacheCount      = 0;
    s_cacheFullLogged = 0;
    memset(s_voice, 0, sizeof(s_voice));
    memset(s_bgm, 0, sizeof(s_bgm));
    s_bgmPaused  = 0;
    s_harryScope = 0;
    s_armed      = 0;
    s_openTried  = 0;
    if (s_ownsAudioSubsystem)
    {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        s_ownsAudioSubsystem = 0;
    }
}

void SrAudio_PlayGain(SrSfx id, float gain)
{
    const SrWav* w;
    const char*  name;
    SrVoice*     vo = NULL;
    int32_t      g;
    int          i;

    if (!Sr_Active() || (int)id < 0 || id >= SR_SFX_COUNT || !SrAudio_Ready())
        return;
    name = id == SR_SFX_DRY_FIRE ? SrAudio_DryFireName() : s_sfxName[id];
    w    = SrAudio_Get(name);
    if (!w)
        return;
    if (!(gain > 0.0f))
        return;
    if (gain > 4.0f)
        gain = 4.0f;
    /* Sd_GetVolSe (0x800478B8) scales SE by globalVolumeSe_C >> 7. */
    g = (int32_t)(gain * 4096.0f) * SrAudio_VolSe() >> 7;

    SDL_LockAudioDevice(s_dev);
    /* RE1 keeps one DirectSound buffer per loaded wav and a replay restarts it
     * (MarniSound.cpp DirectSound::PlaySound: Stop + FlushSourceBuffers), so a
     * sound never stacks on itself -- rapid cursor ticks restart, not pile up. */
    for (i = 0; i < SR_AUD_VOICES && !vo; i++)
    {
        if (s_voice[i].wav == w)
            vo = &s_voice[i];
    }
    for (i = 0; i < SR_AUD_VOICES && !vo; i++)
    {
        if (!s_voice[i].wav)
            vo = &s_voice[i];
    }
    if (!vo)
    {
        vo = &s_voice[0];
        for (i = 1; i < SR_AUD_VOICES; i++)
        {
            if ((int32_t)(s_voice[i].serial - vo->serial) < 0)
                vo = &s_voice[i];
        }
    }
    vo->wav    = w;
    vo->pos    = 0;
    vo->step   = SrAudio_Step(w);
    vo->gain   = g;
    vo->serial = ++s_serial;
    SDL_UnlockAudioDevice(s_dev);

    if (g_SrCfgDebug)
        SH_DBG("[SR] audio: sfx %d '%s' gain %.2f", (int)id, name, (double)gain);
}

void SrAudio_Play(SrSfx id)
{
    SrAudio_PlayGain(id, 1.0f);
}

static void SrAudio_BeginFade(SrBgmCh* ch, int fadeMs)
{
    int32_t frames = (int32_t)((int64_t)fadeMs * SR_AUD_RATE / 1000);
    int32_t step   = frames > 0 ? SR_AUD_FADE_ONE / frames : SR_AUD_FADE_ONE;

    if (step < 1)
        step = 1;
    /* A second, faster stop wins; a slower one must not stretch a fade already running. */
    if (!ch->stopping || step > ch->fadeStep)
        ch->fadeStep = step;
    ch->stopping = 1;
}

void SrAudio_PlayBgm(const char* re1Name, int loop)
{
    const SrWav* w;
    SrBgmCh*     ch = NULL;
    int          i;

    if (!Sr_Active() || !SrAudio_Ready())
        return;
    w = SrAudio_Get(re1Name);
    if (!w)
        return;

    SDL_LockAudioDevice(s_dev);
    /* RE1 update_room_bgm only reloads when the room's BGM group changes, so a
     * request for the track already playing keeps it running. */
    for (i = 0; i < SR_AUD_BGM; i++)
    {
        if (s_bgm[i].wav == w && !s_bgm[i].stopping)
        {
            s_bgm[i].loop = (uint8_t)(loop != 0);
            SDL_UnlockAudioDevice(s_dev);
            return;
        }
    }
    for (i = 0; i < SR_AUD_BGM; i++)
    {
        if (s_bgm[i].wav)
            SrAudio_BeginFade(&s_bgm[i], SR_AUD_SWITCH_FADE_MS);
        else if (!ch)
            ch = &s_bgm[i];
    }
    if (!ch)
    {
        /* All three still fading: take the quietest. */
        ch = &s_bgm[0];
        for (i = 1; i < SR_AUD_BGM; i++)
        {
            if (s_bgm[i].fade < ch->fade)
                ch = &s_bgm[i];
        }
    }
    ch->wav      = w;
    ch->pos      = 0;
    ch->step     = SrAudio_Step(w);
    ch->loop     = (uint8_t)(loop != 0);
    ch->stopping = 0;
    ch->fade     = SR_AUD_FADE_ONE;
    ch->fadeStep = 0;
    SDL_UnlockAudioDevice(s_dev);

    if (g_SrCfgDebug)
        SH_DBG("[SR] audio: bgm '%s' loop=%d", re1Name, loop);
}

void SrAudio_StopBgm(int fadeMs)
{
    int i;

    if (!s_dev)
        return;
    SDL_LockAudioDevice(s_dev);
    for (i = 0; i < SR_AUD_BGM; i++)
    {
        if (!s_bgm[i].wav)
            continue;
        if (fadeMs <= 0)
            s_bgm[i].wav = NULL;
        else
            SrAudio_BeginFade(&s_bgm[i], fadeMs);
    }
    SDL_UnlockAudioDevice(s_dev);
}

/* BGM only: SR menus freeze the world but their cursor/decide SFX must still play. */
void SrAudio_SetPaused(int paused)
{
    if (!s_dev)
        return;
    SDL_LockAudioDevice(s_dev);
    s_bgmPaused = paused != 0;
    SDL_UnlockAudioDevice(s_dev);
}

void SrAudio_SetHarrySfxScope(int on)
{
    s_harryScope = on != 0;
}

int SrAudio_ShSfxFilter(uint16_t sfxId)
{
    size_t i;

    if (!Sr_Active())
        return 0;
    for (i = 0; i < sizeof(s_shMute) / sizeof(s_shMute[0]); i++)
    {
        if (s_shMute[i].id != sfxId)
            continue;
        if (s_shMute[i].when == SR_MUTE_HARRY_SCOPE && !s_harryScope)
            return 0;
        /* Pairs with the '[SFX] Sd_PlaySfx' line right after the hook, so a
         * wrongly muted id shows up as a [SR] swallow with no [SFX] line. */
        if (g_SrCfgDebug)
            SH_DBG("[SR] audio: swallowed SH sfx %u (%s)", (unsigned)sfxId, s_shMute[i].why);
        return 1;
    }
    return 0;
}
