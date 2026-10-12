/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Silent Resident re1data: runtime access to the user's own RE1 PC files.
 * Nothing from RE1 is shipped or cached on disk; every consumer reads the
 * original files from re1_path through these helpers. */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "sh_log.h"
#include "sr_data_internal.h"

extern const char* PcPort_GetGameDataPath(void); /* main_pc.c */

/* RE1 files larger than this are not anything SR reads (biggest is a 16bpp
 * PIX/TIM or an IVM, well under 1 MB); refusing them keeps a wrong re1_path
 * pointing at a movie folder from allocating hundreds of MB. */
#define SR_SLURP_MAX (16u * 1024u * 1024u)

static char s_root[SR_PATH_MAX];
static int  s_rootReady;

enum
{
    SR_KIND_NONE = 0,
    SR_KIND_FILE = 1,
    SR_KIND_DIR  = 2
};

static int sr_stat_kind(const char* path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return SR_KIND_NONE;
    if (S_ISDIR(st.st_mode))
        return SR_KIND_DIR;
    if (S_ISREG(st.st_mode))
        return SR_KIND_FILE;
    return SR_KIND_NONE;
}

static void sr_strip_trailing_sep(char* p)
{
    size_t n = strlen(p);
    /* Keep "/" and "C:/" intact: stripping them would turn a drive root into
     * a drive-relative path. */
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\') && !(n == 3 && p[1] == ':'))
        p[--n] = '\0';
}

/* Resolves rel under base. RE1's own tables mix case ("Bgm_00",
 * "data\\sel_back.pix") and the GOG install is mixed case too; Windows does
 * not care, but a Linux build does, so a failed exact lookup falls back to a
 * per-component case-insensitive directory scan. On failure out still holds
 * the exact path tried, for the caller's log line. Returns SR_KIND_*. */
static int sr_resolve_under(const char* base, const char* rel, char* out, size_t outSize)
{
    char   norm[SR_PATH_MAX];
    char   cur[SR_PATH_MAX];
    char*  comp;
    char*  next;
    size_t i;
    int    n;
    int    kind;

    if (out == NULL || outSize == 0)
        return SR_KIND_NONE;
    out[0] = '\0';
    if (base == NULL || rel == NULL)
        return SR_KIND_NONE;

    if (strlen(rel) >= sizeof(norm))
        return SR_KIND_NONE;
    for (i = 0; rel[i] != '\0'; i++)
        norm[i] = (rel[i] == '\\') ? '/' : rel[i];
    norm[i] = '\0';
    comp = norm;
    while (*comp == '/' || (comp[0] == '.' && comp[1] == '/'))
        comp += (*comp == '/') ? 1 : 2;

    n = (*comp != '\0') ? snprintf(out, outSize, "%s/%s", base, comp) : snprintf(out, outSize, "%s", base);
    if (n < 0 || (size_t)n >= outSize)
    {
        out[0] = '\0';
        return SR_KIND_NONE;
    }
    kind = sr_stat_kind(out);
    if (kind != SR_KIND_NONE)
        return kind;

    n = snprintf(cur, sizeof(cur), "%s", base);
    if (n < 0 || (size_t)n >= sizeof(cur))
        return SR_KIND_NONE;

    /* Hand-split instead of strtok_r: not every Windows CRT declares it. */
    for (; comp != NULL && *comp != '\0'; comp = next)
    {
        DIR*           d;
        struct dirent* e;
        int            found = 0;
        size_t         len   = strlen(cur);

        next = strchr(comp, '/');
        if (next != NULL)
            *next++ = '\0';
        if (comp[0] == '\0' || (comp[0] == '.' && comp[1] == '\0'))
            continue;
        d = opendir(cur);
        if (d == NULL)
            return SR_KIND_NONE;
        while ((e = readdir(d)) != NULL)
        {
            if (strcasecmp(e->d_name, comp) == 0)
            {
                n = snprintf(cur + len, sizeof(cur) - len, "/%s", e->d_name);
                found = (n >= 0 && (size_t)n < sizeof(cur) - len);
                break;
            }
        }
        closedir(d);
        if (!found)
            return SR_KIND_NONE;
    }

    kind = sr_stat_kind(cur);
    if (kind != SR_KIND_NONE)
    {
        n = snprintf(out, outSize, "%s", cur);
        if (n < 0 || (size_t)n >= outSize)
            return SR_KIND_NONE;
    }
    return kind;
}

static void sr_root_compute(void)
{
    char base[SR_PATH_MAX];
    char usa[SR_PATH_MAX];
    int  n;

    if (g_SrCfgRe1Path[0] != '\0')
    {
        n = snprintf(base, sizeof(base), "%s", g_SrCfgRe1Path);
    }
    else
    {
        const char* gd = PcPort_GetGameDataPath();
        n = snprintf(base, sizeof(base), "%s/re1", (gd != NULL && gd[0] != '\0') ? gd : ".");
    }
    if (n < 0 || (size_t)n >= sizeof(base))
        base[0] = '\0';
    sr_strip_trailing_sep(base);

    /* Accept both the bare USA contents (Data/, Enemy/, ...) and the folder
     * that contains USA/, since users copy whichever level of the GOG tree. */
    if (sr_resolve_under(base, "USA/Enemy", usa, sizeof(usa)) == SR_KIND_DIR &&
        sr_resolve_under(base, "USA", usa, sizeof(usa)) == SR_KIND_DIR)
    {
        snprintf(s_root, sizeof(s_root), "%s", usa);
    }
    else
    {
        snprintf(s_root, sizeof(s_root), "%s", base);
    }
    s_rootReady = 1;
}

const char* SrData_Root(void)
{
    if (!s_rootReady)
        sr_root_compute();
    return s_root;
}

int SrData_ResolvePath(const char* rel, char* out, size_t outSize)
{
    char tmp[SR_PATH_MAX];
    int  n;

    if (sr_resolve_under(SrData_Root(), rel, tmp, sizeof(tmp)) != SR_KIND_FILE)
    {
        if (out != NULL && outSize > 0)
            out[0] = '\0';
        return 0;
    }
    if (out == NULL || outSize == 0)
        return 1;
    n = snprintf(out, outSize, "%s", tmp);
    if (n < 0 || (size_t)n >= outSize)
    {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

int SrData_Exists(const char* rel)
{
    char tmp[SR_PATH_MAX];
    return sr_resolve_under(SrData_Root(), rel, tmp, sizeof(tmp)) == SR_KIND_FILE;
}

uint8_t* SrData_Slurp(const char* rel, size_t* outSize)
{
    char     path[SR_PATH_MAX];
    FILE*    f;
    long     len;
    uint8_t* buf;

    if (outSize != NULL)
        *outSize = 0;
    if (sr_resolve_under(SrData_Root(), rel, path, sizeof(path)) != SR_KIND_FILE)
    {
        if (g_SrCfgDebug)
            SH_DBG("[SR] re1data: not found %s", path[0] ? path : (rel ? rel : "(null)"));
        return NULL;
    }
    f = fopen(path, "rb");
    if (f == NULL)
    {
        SH_DBG("[SR] re1data: cannot open %s", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (len = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0)
    {
        SH_DBG("[SR] re1data: cannot size %s", path);
        fclose(f);
        return NULL;
    }
    if ((unsigned long)len > SR_SLURP_MAX)
    {
        SH_DBG("[SR] re1data: %s is %ld bytes, refusing (max %u)", path, len, SR_SLURP_MAX);
        fclose(f);
        return NULL;
    }
    /* +1 so an empty file still yields a non-NULL buffer the caller can free. */
    buf = (uint8_t*)malloc((size_t)len + 1);
    if (buf == NULL)
    {
        fclose(f);
        return NULL;
    }
    if (len > 0 && fread(buf, 1, (size_t)len, f) != (size_t)len)
    {
        SH_DBG("[SR] re1data: short read %s", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    if (outSize != NULL)
        *outSize = (size_t)len;
    if (g_SrCfgDebug)
        SH_DBG("[SR] re1data: read %s (%ld bytes)", path, len);
    return buf;
}

/* Design section 4: without these M1 cannot draw or animate Jill at all, so
 * SR stays off and the game runs as plain pc-port. */
static const char* const s_required[] = {
    "Enemy/CHAR11.EMD",
    "Players/W10.EMW",
    "Players/W12.EMW",
    "Players/W13.EMW",
};

/* UI + sound files (Resident-Duke tools/required-assets.json). Missing ones
 * degrade a screen or a sound, which the owning module handles itself. */
static const char* const s_optional[] = {
    "Data/STATUS.TIM",    "Data/BLUE.TIM",      "Data/Statface.tim",  "Data/ITEMBOXn.TIM",
    "Data/fontus.tim",    "Data/TYPE00.TIM",    "Data/ITEM_ALL.PIX",  "Data/ITEM_MIX.PIX",
    "Data/DIED.TIM",      "Data/TITLE.PIX",     "Data/t_press.tim",   "Data/KAGE.TIM",
    "Sound/bgm_00.wav",   "Sound/bgm_13.wav",   "Sound/cancel.wav",   "Sound/cursor.wav",
    "Sound/decide.wav",   "Sound/evil01.wav",   "Sound/ft_lina.wav",  "Sound/ft_linb.wav",
    "Sound/gun01.wav",    "Sound/gun02.wav",    "Sound/gun03.wav",    "Sound/gun04.wav",
    "Sound/item01.wav",   "Sound/item02.wav",   "Sound/jill04.wav",   "Sound/shot01.wav",
    "Sound/shot02.wav",   "Sound/shot03.wav",   "Sound/shot04.wav",   "Sound/taore_st.wav",
    "Sound/type01.wav",   "Sound/type02.wav",
};

int SrData_Init(void)
{
    char   path[SR_PATH_MAX];
    size_t i;
    int    ok      = 1;
    int    missing = 0;

    sr_root_compute();
    SH_DBG("[SR] re1data: root %s", s_root);
    if (sr_stat_kind(s_root) != SR_KIND_DIR)
    {
        SH_DBG("[SR] re1data: RE1 directory not found (%s); set re1_path in config.cfg", s_root);
        return 0;
    }

    for (i = 0; i < sizeof(s_required) / sizeof(s_required[0]); i++)
    {
        if (sr_resolve_under(s_root, s_required[i], path, sizeof(path)) != SR_KIND_FILE)
        {
            SH_DBG("[SR] re1data: missing required file %s", path[0] ? path : s_required[i]);
            ok = 0;
        }
    }

    for (i = 0; i < sizeof(s_optional) / sizeof(s_optional[0]); i++)
    {
        if (sr_resolve_under(s_root, s_optional[i], path, sizeof(path)) != SR_KIND_FILE)
        {
            SH_DBG("[SR] re1data: missing optional file %s", path[0] ? path : s_optional[i]);
            missing++;
        }
    }
    if (missing > 0)
        SH_DBG("[SR] re1data: %d optional RE1 file(s) missing; affected screens/sounds are skipped", missing);

    return ok;
}
