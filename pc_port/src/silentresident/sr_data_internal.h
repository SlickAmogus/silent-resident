/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SR_DATA_INTERNAL_H
#define SR_DATA_INTERNAL_H

/* Private helpers shared by the re1data files (sr_data_fs.c, sr_data_image.c,
 * sr_data_model.c). Not part of the sr.h contract. */

#include <stddef.h>
#include <stdint.h>

#include "sr.h"

#define SR_PATH_MAX 1024

/* RE1 files are little-endian and the decomp reads them through 32-bit
 * pointers at arbitrary offsets; on the 64-bit host every field goes through
 * these so nothing depends on alignment, endianness or pointer width. */
static inline uint16_t SrRd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline int16_t  SrRdS16(const uint8_t* p) { return (int16_t)SrRd16(p); }
static inline uint32_t SrRd32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Parsed TIM layout; offsets are relative to the TIM start. */
typedef struct
{
    int    pmode;    /* flags & 3: 0 4bpp, 1 8bpp, 2 16bpp, 3 24bpp */
    int    bpp;
    int    hasClut;
    size_t clutData; /* first CLUT word */
    int    clutW, clutH;
    size_t imgData;  /* first image word */
    int    imgW16, imgH;
    int    texW;     /* width in texels */
    size_t end;      /* first byte after the image block */
} SrTimInfo;

/* 1 if data[0..size) holds a well-formed TIM whose blocks fit. */
int SrData__TimParse(const uint8_t* data, size_t size, SrTimInfo* out);

/* PSX 15-bit colour -> RGBA8 with the PSX/PsyCross transparency rule
 * (hires_override.c bgr555_to_rgba). */
void SrData__Bgr555(uint16_t c, uint8_t* out);

#endif /* SR_DATA_INTERNAL_H */
