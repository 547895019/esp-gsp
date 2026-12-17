/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */

/*
 * gsp_codec.c.obj / gsp_codec_<flavor>.c.obj reconstruction — private ABI.
 *
 * These declarations reproduce the layout and symbol contract of the closed
 * prebuilt library (projects/esp-gsp/prebuilt/esp32s31).  Struct offsets are
 * verified against the .obj disassembly; do not reorder fields.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* IDF logging v2 runtime entry — used by the codec CU error paths. */
void esp_log(uint8_t level, const char *tag, const char *format, ...);
uint32_t esp_log_timestamp(void);

/* ------------------------------------------------------------------ */
/* gsp_image_t — resource descriptor handed to the codec layer (60B on RV32). */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t       *buf;      /* @0   */
    uint32_t       len;      /* @4   */
    uint32_t       id;       /* @8   */
    uint32_t       meta0;    /* @12  (opaque; prebuilt keeps @12..15 dark) */
    uint8_t       *src;      /* @16  */
    uint32_t       _20;      /* @20  (opaque to the codec layer)        */
    uint32_t       _24;      /* @24  (opaque to the codec layer)        */
    uint16_t       w;        /* @28  */
    uint16_t       h;        /* @30  */
    uint8_t        codec;    /* @32  */
    uint8_t        fmt;      /* @33  */
    uint8_t        sub;      /* @34  */
    uint8_t        _35;
    uint8_t        _36;
    uint8_t        stream;   /* @37  (bit 0) */
    uint8_t       opaque_tail[22]; /* @38..59: preserved by cache staging */
} gsp_image_t;

/* --------------------------------------------------------------- */
/* gsp_surface_t — decode destination descriptor (36B accessed).    */
/* Fields @28/@32 carry aux-plane geometry (opaque to most codecs;  */
/* the rle16_a8 CU copies them into its nested surface verbatim).   */
/* --------------------------------------------------------------- */

typedef struct {
    uint8_t       *buf;      /* @0   */
    uint32_t       size;     /* @4   */
    uint32_t       stride;   /* @8   */
    uint32_t       base_px;  /* @12  (qoi: linear pixel offset base) */
    uint8_t       *src;      /* @16  (row cursor / fmt7 plane span)  */
    uint16_t       w;        /* @20  */
    uint16_t       h;        /* @22  */
    uint8_t        fmt;      /* @24  */
    uint8_t        sub;      /* @25  */
    uint16_t       _26;      /* @26  */
    union {
        uint32_t   _28;      /* @28  (aux stride — passthrough)      */
        void      *_28_ptr;  /* @28  (aux-plane descriptor pointer)  */
    };
    uint32_t       _32;      /* @32  (aux size   — passthrough)      */
} gsp_surface_t;            /* 36 bytes */

/* ------------------------------------------------------------- */
/* Region rect handed to *_decode_region (u16 packed, 8 bytes).   */
/* ------------------------------------------------------------- */

typedef struct {
    uint16_t x;                /* @0 */
    uint16_t y;                /* @2 */
    uint16_t w;                /* @4 */
    uint16_t h;                /* @6 */
} gsp_region_rect_t;

/* ------------------------------------------------------ */
/* Codec stats accumulator (136B): state + 16 × u64.       */
/* ------------------------------------------------------ */

typedef struct {
    uint64_t   _head;          /* @0..7 (state byte + pad; ref: counters at +8) */
    uint32_t   counters[32];   /* @8..135 (u32 slots; increments and the
                                 * merge both operate on 32-bit fields)  */
} gsp_codec_stats_t;

/* Snapshot: out must be a >=128B buffer; returns &s_codec_stats_lock
 * (non-NULL on success, NULL only when out==NULL). src may be NULL. */
int gsp_image_probe(const uint8_t *data, uint32_t len,
                    uint8_t *out_codec, uint16_t *out_w, uint16_t *out_h);

/* Snapshot: out must be a >=128B buffer; returns &s_codec_stats_lock
 * (non-NULL on success, NULL only when out==NULL). src may be NULL. */
void *gsp_codec_stats_snapshot(gsp_codec_stats_t *src, void *out);
/* part.0 worker: dst stats + a raw 128B blob (blob[k] <-> counters[k]). */
void gsp_codec_stats_merge_part_0(gsp_codec_stats_t *dst, const uint32_t *blob);
void gsp_codec_stats_merge(gsp_codec_stats_t *dst, const uint32_t *src);
/* fmt 0 →2, 1 →3, 2 →4, 3 →4, 7 →2, else 0 (bytes per pixel) */
int decoded_pixel_bytes(int fmt);

/* ------------------------------------------------------------------ */
/* Extern hooks into the JPEG / PNG / accel CUs (not reconstructed    */
/* yet — forwarded to the prebuilt archive during hybrid linking).    */
/* ------------------------------------------------------------------ */

typedef struct {
    int  (*dsws)(const gsp_image_t *img, gsp_surface_t *dst, void *stats);
    int  (*dsws7)(const gsp_image_t *img, gsp_surface_t *dst, void *stats);
    int  (*stream_prepare)(const uint8_t *buf, uint64_t ts, uint16_t w,
                           uint32_t unused, void *out);
    int  (*extend)(const void *, ...);
    int  (*scale3)(const void *, ...);
    void (*release_scratch)(void);
    int  (*verify)(const void *, ...);
    void (*workspace_clear)(void *ws);
    int  (*extent)(void *unused_a0, const gsp_image_t *img, void *out, void *a3);
    int  (*prepare)(const void *, ...);
} gsp_jpeg_vtable_t;

extern void *const gsp_codec_jpeg_provider[10] __attribute__((weak));
extern void *const gsp_codec_png_provider[3] __attribute__((weak));
extern long  gsp_accel_try_scale(uint8_t *dst, long dw, long dh, const uint8_t *src,
                                 long sw, long sh, long format);
/* 6 args; writes a 24B layout record through `out` (byte size at out[5]),
 * returns 0 on success, -13 (unsupported fmt) or -11 (alloc/geom fail).   */
extern long  gsp_image_layout_compute(long fmt, long w, long h, long flag,
                                      long plane, void *out);
/* (type, bytes) -> buffer pointer (len pair-return ignored by codec CU).  */
extern long  gsp_image_buffer_alloc(long type, long bytes);
extern void  gsp_image_buffer_free(void *ptr);

/* FreeRTOS/ESP port critical-section entries (stats accumulator guard).  */
/* Lock ABI: ref passes a volatile lock object (8B spinlock in .sdata);
 * declare the parameter volatile-qualified so the calls stay warning-clean. */
extern void *xPortEnterCriticalTimeout(volatile void *lock, long timeout);
extern void  vPortExitCriticalMultiCore(volatile void *lock);

#ifdef __cplusplus
}
#endif
