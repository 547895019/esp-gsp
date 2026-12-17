/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */

/*
 * gsp_codec.c reconstruction — codec dispatch / data layer.
 *
 * Transcribed from projects/esp-gsp/prebuilt/esp32s31/libesp-gsp.a
 * (gsp_codec.c.obj, riscv32-esp-elf-gcc -O2, rv32imafc ilp32f).
 * Struct offsets and control flow verified against the .obj disassembly
 * and its relocation records.  Where the optimizer inlined original C code
 * this file reproduces the *behavior* of the machine code, not the original
 * source shape.
 */

#include "gsp_codec_priv.h"

#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <stdio.h>

/* Critical-section pair for the stats lock.  In an IDF build the real
 * FreeRTOS headers expand portENTER_CRITICAL/portEXIT_CRITICAL per core
 * count — the two shapes the archive objects reference across targets:
 *   SMP   (s31/p4/h4): xPortEnterCriticalTimeout(mux,-1) / vPortExitCriticalMultiCore(mux)
 *   unicore (c2/c3/c5/c6): vPortEnterCritical() / vPortExitCritical()   (mux discarded)
 * The standalone shim mirrors the SMP expansion used by the esp32s31 ref. */
#ifdef GSP_RECON_FREERTOS_SHIM
#include "freertos_shim.h"
#else
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#endif

/* esp_timer_get_time reference (used in image_cache_prepare timing) */
extern int64_t esp_timer_get_time(void);

/* IDF runtime hooks (hybrid link / esp-emu build) */
extern void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);
extern size_t heap_caps_get_total_size(uint32_t caps);
enum { REGION_CAP_SPIRAM = 0x400, REGION_CAP_INTERNAL = 0x800, REGION_CAP_8BIT = 4 };

/* ------------------------------------------------------------------ */
/* Flavor decode entry points (defined in gsp_codec_<flavor>.c).       */
/* ------------------------------------------------------------------ */

extern int gsp_codec_qoi_decode(const gsp_image_t *img, gsp_surface_t *dst);
extern int gsp_codec_qoi_decode_region(const gsp_image_t *img,
                                       const gsp_region_rect_t *rect,
                                       gsp_surface_t *dst, void *resume);
extern int gsp_codec_rle16_decode(const gsp_image_t *img, gsp_surface_t *dst);
extern int gsp_codec_rle16_decode_region(const gsp_image_t *img,
                                         const gsp_region_rect_t *rect,
                                         gsp_surface_t *dst, void *resume);
extern int gsp_codec_rle16_a8_decode(const gsp_image_t *img, gsp_surface_t *dst);
extern int gsp_codec_rle16_a8_decode_region(const gsp_image_t *img,
                                            const gsp_region_rect_t *rect,
                                            gsp_surface_t *dst, void *resume);
extern int gsp_codec_rle32_decode(const gsp_image_t *img, gsp_surface_t *dst);
extern int gsp_codec_rle32_decode_region(const gsp_image_t *img,
                                         const gsp_region_rect_t *rect,
                                         gsp_surface_t *dst, void *resume);

/* ------------------------------------------------------------------ */
/* Statics                                                            */
/* ------------------------------------------------------------------ */

/* .sdata.s_codec_stats_lock — 8-byte portMUX spinlock (owner + count),
 * guarded by portENTER_CRITICAL/portEXIT_CRITICAL in the stats merge/snapshot
 * paths.  ref nm shows st_size = 8 with initial bytes ffff3fb3 00000000
 * (SPINLOCK_FREE owner, zero count) = portMUX_INITIALIZER_UNLOCKED.  On a
 * unicore target the port macros discard the mux and the object is elided,
 * exactly as in the c2/c3/c5/c6 archive objects. */
static portMUX_TYPE s_codec_stats_lock = portMUX_INITIALIZER_UNLOCKED;

/* Provider slots live in separate CUs (jpeg/png, hybrid-linked).  They are
 * accessed through fixed slot offsets; keep them as opaque object slots. */

/* Region checkpoint codecs: 1, 5, 8 and 9. */
#define REGION_DECODABLE_MASK 802u

typedef struct {
    gsp_surface_t surface;
    void *png;
    void *scratch;
    uint32_t scratch_size;
    uint8_t scaled, jpeg, retry, provider_owned;
} codec_workspace_t;

#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(codec_workspace_t) == 52, "S31 workspace ABI");
_Static_assert(offsetof(codec_workspace_t, scaled) == 48, "S31 workspace flags");
#endif

typedef struct {
    uint8_t *buf;
    uint32_t size, stride, base_px;
    uint16_t w, h;
    uint8_t fmt, sub;
    uint16_t reserved;
} region_result_t;

enum { REGION_SLOTS = 8 };

typedef struct {
    const uint8_t *buf;
    uint32_t len, id;
    const uint8_t *src;
    uint32_t stamp;
    uint16_t w, h;
    uint8_t codec, fmt, sub, valid;
    struct {
        uint16_t row;
        uint8_t opaque[270];
    } state;
} region_slot_t;

typedef struct {
    uint8_t *buf;
    uint32_t capacity;
    uint8_t busy;
    region_slot_t *slots;
    uint32_t clock, hits, misses;
} region_context_t;

#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(region_result_t) == 24 && offsetof(region_result_t, w) == 16, "region result ABI");
_Static_assert(sizeof(region_slot_t) == 300 && offsetof(region_slot_t, state) == 28, "checkpoint ABI");
_Static_assert(sizeof(region_context_t) == 28 && offsetof(region_context_t, slots) == 12, "reuse ABI");
#endif

/* Forward declarations (vtable builders reference functions defined later). */
static int  region_decoder_decode(void *self, const gsp_image_t *img,
                                  const gsp_region_rect_t *rect, region_result_t *out);
static int  reusable_region_decoder_decode(void *self, const gsp_image_t *img,
                                           const gsp_region_rect_t *rect,
                                           region_result_t *out);
static void reusable_region_decoder_release(void *self, void **slotp);
extern unsigned long esp_log_timestamp(void);
static int  decode_to_surface_with_stats(const gsp_image_t *img,
                                         gsp_surface_t *dst,
                                         uint32_t *stats);
static void codec_workspace_clear(codec_workspace_t *ws);
__attribute__((noinline)) static int codec_image_cache_decode_with_stats(
    uint32_t *stats, gsp_image_t *img, gsp_surface_t *dst);
int  gsp_codec_decode_region_resume(const gsp_image_t *img,
                                           const gsp_region_rect_t *rect,
                                           gsp_surface_t *dst, void *checkpoint);
static int  decoded_pixel_bytes(int fmt);
static void checkpoint_clock_rebase(void *ckpt);
static void gsp_codec_stats_merge_part_0(gsp_codec_stats_t *dst, const uint32_t *blob);
static void stats_u64_add(uint32_t *st, long slot, uint64_t v);
long gsp_codec_scale_software(uint8_t *dstbuf, long dw, long dh, long dstride,
                              const uint8_t *srcbuf, long sw, long sh,
                              long srclen, uint8_t fmt);


/* ================================================================== */
/* decode_to_surface_with_stats — codec dispatch + fast path (codec 0). */
/* ================================================================== */

__attribute__((always_inline)) static inline int d2sws_raw(
    const gsp_image_t *img, gsp_surface_t *dst)
{
    long bpp = decoded_pixel_bytes(img->fmt);
    if (bpp == 0) {
        return -13;
    }
    if (dst->fmt != img->fmt || dst->sub != img->sub ||
        dst->w != img->w || dst->h != img->h) {
        return -13;
    }
    if ((img->sub == 3) != (img->fmt == 7)) {
        return -1;
    }
    uint32_t rowsz = (uint32_t)bpp * img->w;
    uint32_t chroma = dst->src ? (uint32_t)(uintptr_t)dst->src : img->w;
    if (img->_20 < rowsz || img->h == 0) {
        return -1;
    }
    if (rowsz - 1 >= img->len) {
        return -1;
    }
    /* full geometry (divu chains) */
    if ((img->len - rowsz) / img->_20 < (uint32_t)(img->h - 1)) {
        return -1;
    }
    uint32_t mstride = (dst->size < dst->stride) ? dst->size : dst->stride;
    if (mstride < rowsz) {
        return -1;
    }
    if ((dst->size - rowsz) / dst->stride < (uint32_t)(dst->h - 1)) {
        return -1;
    }
    if (img->fmt == 7) {
        if (img->_24 < img->_20 * (img->h - 1u) + rowsz) {
            return -1;
        }
        if (dst->base_px < (uint32_t)(dst->h - 1) * dst->stride + rowsz) {
            return -1;
        }
        if (img->_24 > img->len || img->len - img->_24 < img->w) {
            return -1;
        }
        if ((img->len - img->_24 - img->w) / img->w < (uint32_t)(img->h - 1)) {
            return -1;
        }
        if (dst->size < dst->base_px) {
            return -1;
        }
        uint32_t span = dst->size - dst->base_px;
        uint32_t m2 = (span < chroma) ? span : chroma;
        if (m2 < img->w) {
            return -1;
        }
        if ((span - img->w) / chroma < (uint32_t)(img->h - 1)) {
            return -1;
        }
    } else if (img->_24 != 0 || dst->base_px != 0) {
        return -1;
    }
    /* .L98 overlap guard */
    uintptr_t iend = (uintptr_t)img->buf + img->len;
    uintptr_t dend = (uintptr_t)dst->buf + dst->size;
    if (iend < (uintptr_t)img->buf || dend < (uintptr_t)dst->buf) {
        return -1;
    }
    if ((uintptr_t)img->buf < dend && (uintptr_t)dst->buf < iend) {
        return -1;
    }
    uint32_t h = img->h;
    if (rowsz != dst->stride || rowsz != img->_20 ||
        (img->fmt == 7 && chroma != img->w)) {
        for (uint32_t y = 0; y < h; y++) {
            memcpy(dst->buf + dst->stride * y, img->buf + img->_20 * y,
                   rowsz);
            if (img->fmt == 7) {
                memcpy(dst->buf + dst->base_px + chroma * y,
                       img->buf + img->_24 + img->w * y, img->w);
            }
        }
    } else {
        uint32_t total = img->_20 * (h - 1) + rowsz;
        memcpy(dst->buf, img->buf, total);
        if (img->fmt == 7) {
            memcpy(dst->buf + dst->base_px, img->buf + img->_24,
                   (uint32_t)img->w * h);
        }
    }
    return 0;
}

static int decode_to_surface_with_stats(const gsp_image_t *img,
                                        gsp_surface_t *dst,
                                        uint32_t *stats)
{
    if (!img || !dst || !img->buf || !dst->buf) {
        return -1;
    }
    const char *tag = "gsp_codec";
    unsigned codec = img->codec;
    int rc;
    if (codec == 5) {
        rc = gsp_codec_qoi_decode(img, dst);
        if (stats) ++stats[rc ? 11 : 10];
    } else if (codec > 5) {
        if (codec == 8) {
            rc = gsp_codec_rle16_a8_decode(img, dst);
            if (stats) ++stats[rc ? 13 : 12];
        } else if (codec == 9) {
            rc = gsp_codec_rle32_decode(img, dst);
            if (stats) ++stats[rc ? 13 : 12];
        } else if (codec == 7) {
            if (gsp_codec_jpeg_provider) {
                typedef int (*jpeg_decode_fn)(const gsp_image_t *, gsp_surface_t *, uint32_t *);
                rc = ((jpeg_decode_fn)gsp_codec_jpeg_provider[2])(img, dst, stats);
            } else {
                esp_log(1, tag, "E (%lu) %s: JPEG support is not linked into this build: codec=%u resource_id=%u\n",
                        (unsigned long)esp_log_timestamp(), tag, codec, (unsigned)img->id);
                rc = -13;
            }
        } else {
            goto unsupported;
        }
    } else if (codec == 1) {
        rc = gsp_codec_rle16_decode(img, dst);
        if (stats) ++stats[rc ? 13 : 12];
    } else if (codec < 2) {
        rc = d2sws_raw(img, dst);
    } else if (codec == 2) {
        if (gsp_codec_jpeg_provider) {
            typedef int (*jpeg_decode_fn)(const gsp_image_t *, gsp_surface_t *, uint32_t *);
            rc = ((jpeg_decode_fn)gsp_codec_jpeg_provider[1])(img, dst, stats);
        } else {
            esp_log(1, tag, "E (%lu) %s: JPEG support is not linked into this build: codec=%u resource_id=%u\n",
                    (unsigned long)esp_log_timestamp(), tag, codec, (unsigned)img->id);
            rc = -13;
        }
    } else if (codec == 3) {
        if (gsp_codec_png_provider) {
            typedef int (*png_decode_fn)(const gsp_image_t *, gsp_surface_t *);
            rc = ((png_decode_fn)gsp_codec_png_provider[0])(img, dst);
        } else {
            esp_log(1, tag, "E (%lu) %s: PNG support is not linked into this build: resource_id=%u\n",
                    (unsigned long)esp_log_timestamp(), tag, (unsigned)img->id);
            rc = -13;
        }
        if (stats) ++stats[rc ? 15 : 14];
    } else {
unsupported:
        esp_log(2, tag, "W (%lu) %s: No decoder for codec: codec=%u resource_id=%u\n",
                (unsigned long)esp_log_timestamp(), tag, codec, (unsigned)img->id);
        rc = -13;
    }
    if (stats && rc) ++stats[16];
    return rc;
}

/* ================================================================== */
/* codec_image_cache_decode_with_stats — aux-plane dispatch paths.     */
/* ================================================================== */

/* Pixel centers in Q8. Carry the remainder across pixels to avoid drift. */
typedef struct {
    uint32_t pos, rem, step, carry, den, limit;
} scale_axis_t;

static inline __attribute__((always_inline)) scale_axis_t scale_axis(uint32_t src, uint32_t dst)
{
    uint32_t den = dst * 2u;
    return (scale_axis_t){
        (src << 8) / den, (src << 8) % den,
        (src << 9) / den, (src << 9) % den, den, (src - 1u) << 8
    };
}

static inline __attribute__((always_inline)) uint32_t scale_next(scale_axis_t *axis)
{
    uint32_t q = axis->pos < 128u ? 0 : axis->pos - 128u;
    axis->pos += axis->step;
    axis->rem += axis->carry;
    if (axis->rem >= axis->den) {
        axis->rem -= axis->den;
        ++axis->pos;
    }
    return q < axis->limit ? q : axis->limit;
}

/* Two constant specializations: packed RGBA or an independent A8 plane. */
static inline __attribute__((always_inline)) void scale_alpha_pixels(
    uint8_t *dst, uint32_t dw, uint32_t dh, uint32_t dstride,
    const uint8_t *src, uint32_t sw, uint32_t sh, uint32_t sstride, int rgba)
{
    if (!dw || !dh || !sw || !sh) {
        return;
    }
    uint32_t pixel = rgba ? 4u : 1u;
    scale_axis_t vertical = scale_axis(sh, dh);
    const scale_axis_t horizontal = scale_axis(sw, dw);
    for (uint32_t y = 0; y < dh; ++y) {
        uint32_t v = scale_next(&vertical);
        uint32_t iy = v >> 8, fy = v & 255u;
        const uint8_t *top = src + iy * sstride;
        const uint8_t *bottom = iy + 1 < sh ? top + sstride : top;
        uint8_t *out = dst + y * dstride;
        scale_axis_t axis = horizontal;
        for (uint32_t x = 0; x < dw; ++x, out += pixel) {
            uint32_t u = scale_next(&axis);
            uint32_t ix = u >> 8, fx = u & 255u;
            uint32_t left = ix * pixel, right = ix + 1 < sw ? left + pixel : left;
            if (!rgba) {
                uint32_t a = top[left] * (256u - fx) + top[right] * fx;
                uint32_t b = bottom[left] * (256u - fx) + bottom[right] * fx;
                *out = (uint8_t)((a * (256u - fy) + b * fy + 0x8000u) >> 16);
                continue;
            }
            const uint8_t *samples[4] = {top + left, top + right, bottom + left, bottom + right};
            uint32_t weights[4] = {(256u - fy) * (256u - fx), (256u - fy) * fx,
                                   fy * (256u - fx), fy * fx};
            uint32_t alpha = 0;
            for (unsigned i = 0; i < 4; ++i) {
                alpha += samples[i][3] * weights[i];
            }
            out[3] = (uint8_t)((alpha + 0x8000u) >> 16);
            /* Normalize with unrounded alpha, not the stored 8-bit value. */
            for (unsigned c = 0; c < 3; ++c) {
                uint32_t sum = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    sum += samples[i][3] * weights[i] * samples[i][c];
                }
                out[c] = alpha ? (uint8_t)((sum + alpha / 2) / alpha) : 0;
            }
        }
    }
}

__attribute__((noinline)) static int codec_image_cache_decode_with_stats(
    uint32_t *stats, gsp_image_t *img, gsp_surface_t *dst)
{
    uint8_t *aux = dst->_28_ptr;
    int scaled = aux && aux[48];
    int jpeg = aux && aux[49];
    gsp_surface_t inner;
    const gsp_image_t *input = img;
    gsp_image_t staged;
    if (scaled) {
        memcpy(&inner, aux, sizeof(inner));
        staged = *img;
        staged.w = inner.w;
        staged.h = inner.h;
        input = &staged;
    } else {
        inner = *dst;
    }
    if (jpeg) {
        inner._28_ptr = aux + 40;
    } else if (aux) {
        memcpy(&inner._28_ptr, aux + 36, sizeof(inner._28_ptr));
    }
    const uint8_t *src = inner.buf;
    uint32_t sw = inner.w, sh = inner.h, stride = inner.stride;
    uint32_t alpha_offset = dst->base_px;
    uint8_t original_fmt = dst->fmt;
    int64_t start = esp_timer_get_time();
    int rc;
    if (jpeg) {
        typedef int (*decode_fn)(const gsp_image_t *, gsp_surface_t *, void *);
        decode_fn decode = (decode_fn)gsp_codec_jpeg_provider[5];
        rc = decode(input, &inner, stats);
    } else {
        rc = decode_to_surface_with_stats(input, &inner, stats);
    }
    if (stats) {
        ++stats[0];
        stats_u64_add(stats, 2, (uint64_t)(esp_timer_get_time() - start));
        if (rc && jpeg) {
            ++stats[16];
        } else if (!rc && !scaled) {
            stats_u64_add(stats, 8, dst->size);
            if (jpeg) {
                ++stats[17];
                ++stats[19];
            }
        }
    }
    if (rc || !scaled) {
        return rc;
    }

    start = esp_timer_get_time();
    uint32_t dw = dst->w, dh = dst->h;
    uint8_t fmt = dst->fmt;
    int accelerated = 0;
    if (fmt == 2) {
        scale_alpha_pixels(dst->buf, dw, dh, dst->stride, src, sw, sh, sw * 4u, 1);
    } else {
        uint8_t mode = (fmt == 0 || fmt == 7) ? 0 : 1;
        uint32_t bpp = mode ? (uint32_t)decoded_pixel_bytes(original_fmt) : 2u;
        if (dw * bpp == dst->stride && sw * bpp == stride && (!mode || fmt == 1)) {
            accelerated = gsp_accel_try_scale(dst->buf, dw, dh, src, sw, sh, mode) != 0;
        }
        if (!accelerated) {
            gsp_codec_scale_software(dst->buf, dst->w, dst->h, dst->stride,
                                     src, sw, sh, stride, mode);
        }
    }
    if (alpha_offset) {
        uint32_t pitch = dst->src ? (uint32_t)(uintptr_t)dst->src : dst->w;
        scale_alpha_pixels(dst->buf + dst->base_px, dst->w, dst->h, pitch,
                           src + inner.base_px, sw, sh, (uint32_t)(uintptr_t)inner.src, 0);
    }
    if (stats) {
        stats_u64_add(stats, 6, (uint64_t)(esp_timer_get_time() - start));
        stats_u64_add(stats, 8, dst->size);
        ++stats[17];
        ++stats[accelerated ? 18 : 19];
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* probe_geometry_unusable                                            */
/* ------------------------------------------------------------------ */

int gsp_codec_probe_geometry_unusable(const gsp_image_t *img, int codec,
                                      int pw, int ph)
{
    int r;
    if (img == NULL) {
        r = 0;
        goto out;
    }
    if (img->codec == 7) {
        return 1;
    }
    uint32_t w = img->w;
    if (codec != 2 || img->codec != 2 || w > 0xFFF0 || img->h > 0xFFF0) {
        return 0;
    }
    uint32_t w16 = (w + 15u) & ~15u;
    uint32_t h16 = ((uint32_t)img->h + 15u) & ~15u;
    int bpp = decoded_pixel_bytes(img->fmt);
    if (bpp == 0 || pw - w16 != 0 || ph - h16 != 0) {
        r = 0;
        goto out;
    }
    uint64_t row = (uint64_t)w16 * (uint32_t)bpp;
    r = (row == img->_20 && row * h16 == img->meta0) ? 1 : 0;
out:
    return r;
}

/* ------------------------------------------------------------------ */
/* image_cache_extent                                                 */
/* ------------------------------------------------------------------ */

int gsp_codec_image_cache_extent(void *unused_a0, const gsp_image_t *img,
                                 void *out, void *a3)
{
    (void)unused_a0;
    if (img == NULL || out == NULL || a3 == NULL) {
        return 0;
    }
    void **jpeg = (void **)gsp_codec_jpeg_provider;
    if (img->codec == 2 && img->buf != NULL && jpeg != NULL && jpeg[9] != NULL) {
        /* ref tail: mv a0,a1; mv a1,a2; mv a2,a3; jr — slot +36 receives
         * (img, out, a3); the leading a0 is dropped by the forwarding. */
        return ((int (*)(const gsp_image_t *, void *, void *))jpeg[9])
               (img, out, a3);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* gsp_image_probe                                                    */
/* ------------------------------------------------------------------ */

int gsp_image_probe(const uint8_t *data, uint32_t len,
                    uint8_t *out_codec, uint16_t *out_w, uint16_t *out_h)
{
    if (data == NULL) return -1;
    if (out_codec == NULL) return -1;
    if (out_w == NULL || out_h == NULL) return -1;
    if (len < 16) return -1;
    uint8_t b0 = data[0];
    if (b0 == 137) {
        if (data[1] != 80) return -13;
        if (data[2] != 78) return -13;
        if (data[3] != 71) return -13;
        if (len < 24) return -13;
        uint32_t hh = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16) |
                      ((uint32_t)data[22] << 8) | (uint32_t)data[23];
        uint32_t ww = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16) |
                      ((uint32_t)data[18] << 8) | (uint32_t)data[19];
        if (ww == 0 || ww > 0xFFFF) return -11;
        if (hh == 0 || hh > 0xFFFF) return -11;
        *out_codec = 3;
        *out_w = (uint16_t)ww;
        *out_h = (uint16_t)hh;
        return 0;
    }
    if (b0 == 113) {
        if (data[1] != 111) return -13;
        if (data[2] != 105) return -13;
        if (data[3] != 102) return -13;
        uint32_t hh = ((uint32_t)data[8] << 24) | ((uint32_t)data[9] << 16) |
                      ((uint32_t)data[10] << 8) | (uint32_t)data[11];
        uint32_t ww = ((uint32_t)data[4] << 24) | ((uint32_t)data[5] << 16) |
                      ((uint32_t)data[6] << 8) | (uint32_t)data[7];
        if (ww == 0 || ww > 0xFFFF) return -11;
        if (hh == 0 || hh > 0xFFFF) return -11;
        *out_codec = 5;
        *out_w = (uint16_t)ww;
        *out_h = (uint16_t)hh;
        return 0;
    }
    if (b0 != 255) return -13;
    if (data[1] != 216) return -13;
    uint32_t off = 2;
    for (;;) {
        const uint8_t *p = data + off;
        uint32_t n1 = off + 1;
        if (p[0] == b0) {
            uint8_t m = p[1];
            off += 2;
            if (m == b0) {
                off = n1;
            } else if ((uint8_t)(m + 64) < 16 && (m & 0xF7) != 0xC4) {
                if (m != 200) {
                    *out_codec = 2;
                    *(volatile uint16_t *)out_h =
                        (uint16_t)(((uint32_t)p[5] << 8) | (uint32_t)p[6]);
                    uint16_t w = (uint16_t)(((uint32_t)p[7] << 8) | (uint32_t)p[8]);
                    *(volatile uint16_t *)out_w = w;
                    uint16_t h = (uint16_t)(((uint32_t)p[5] << 8) | (uint32_t)p[6]);
                    if (w == 0) return -6;
                    if (h == 0) return -6;
                    return 0;
                }
                off += (uint32_t)((p[2] << 8) | p[3]);
            } else {
                off += (uint32_t)((p[2] << 8) | p[3]);
            }
        } else {
            off = n1;
        }
        if (len < off + 9) return -6;
    }
}

/* ------------------------------------------------------------------ */
/* image_cache_prepare / decode                                       */
/* ------------------------------------------------------------------ */

static inline __attribute__((always_inline)) void *codec_alloc_retry(uint32_t bytes)
{
    void *buf = (void *)(uintptr_t)gsp_image_buffer_alloc(2, bytes);
    if (!buf) {
        if (gsp_codec_jpeg_provider && gsp_codec_jpeg_provider[6]) {
            ((void (*)(void))gsp_codec_jpeg_provider[6])();
        }
        buf = (void *)(uintptr_t)gsp_image_buffer_alloc(2, bytes);
    }
    return buf;
}

int gsp_codec_image_cache_prepare(gsp_codec_stats_t *stats, gsp_image_t *img,
                                  gsp_surface_t *dst, long mode, void **out_ws)
{
    if (!out_ws) return -1;
    *out_ws = NULL;
    if (!img || !dst || !img->buf || !dst->w || !dst->h) return -1;
    if ((img->stream & 1) && img->codec == 2 && !dst->fmt) return 0;

    codec_workspace_t ws = {0};
    void *const *jpeg = gsp_codec_jpeg_provider;
    uint8_t codec = 0;
    uint16_t w = 0, h = 0;
    unsigned bpp = (dst->fmt <= 2 || dst->fmt == 7) ? decoded_pixel_bytes(dst->fmt) : 0;
    uint64_t start = esp_timer_get_time();
    int probe = bpp ? gsp_image_probe(img->buf, img->len, &codec, &w, &h) : -1;
    _Alignas(8) uint32_t blob[32] = {0};
    stats_u64_add(blob, 4, (uint64_t)esp_timer_get_time() - start);
    if (stats) gsp_codec_stats_merge_part_0(stats, blob);

    int rc = 0;
    /* A failed probe disables scaling, not the underlying decoder. */
    if (!probe && (dst->w != w || dst->h != h) && w && h &&
        !gsp_codec_probe_geometry_unusable(img, codec, w, h)) {
        typedef int (*plan_fn)(unsigned, unsigned, unsigned, unsigned, long, uint16_t *, uint16_t *);
        typedef uint32_t (*size_fn)(unsigned, unsigned, long);
        typedef int (*stage_fn)(const gsp_image_t *, gsp_surface_t *);
        uint16_t sw = w, sh = h;
        ws.scaled = 1;
        if (img->codec == 2 && (dst->fmt > 1 || !dst->base_px) && jpeg &&
            (*(const uint8_t *)jpeg != 1 || mode) && jpeg[3] && jpeg[5] &&
            ((plan_fn)jpeg[3])(sw, sh, dst->w, dst->h, mode, &w, &h)) {
            ws.jpeg = 1;
            if (jpeg[4]) {
                size_fn size = (size_fn)jpeg[4];
                ws.scratch_size = size(sw, dst->fmt, mode);
                if (ws.scratch_size) {
                    ws.scratch = codec_alloc_retry(ws.scratch_size);
                    if (!ws.scratch) return -11;
                } else if (!mode && size(sw, dst->fmt, 1)) {
                    uint16_t rw, rh;
                    ws.retry = ((plan_fn)jpeg[3])(sw, sh, dst->w, dst->h, 1, &rw, &rh);
                }
            }
            ws.scaled = w != dst->w || h != dst->h || ((uintptr_t)dst->buf & 15u) ||
                        dst->stride != w * bpp;
        } else if (mode != 1 && !dst->base_px && img->codec == 2 && jpeg && jpeg[7] && jpeg[8]) {
            gsp_image_t staged = *img;
            staged.w = w;
            staged.h = h;
            staged.fmt = dst->fmt;
            rc = ((stage_fn)jpeg[7])(&staged, &ws.surface);
            if (rc && rc != -13) goto fail;
            ws.provider_owned = !rc;
        }
        if (ws.scaled && !ws.provider_owned) {
            uint32_t layout[6];
            rc = gsp_image_layout_compute(dst->fmt, w, h, 1, dst->base_px != 0, layout);
            if (rc) goto fail;
            ws.surface = (gsp_surface_t){
                .buf = codec_alloc_retry(layout[5]), .size = layout[5], .stride = layout[1],
                .base_px = layout[4], .src = (uint8_t *)(uintptr_t)layout[3],
                .w = w, .h = h, .fmt = dst->fmt, .sub = dst->sub,
            };
            if (!ws.surface.buf) { rc = -11; goto fail; }
        }
    }
    if (img->codec == 3) {
        typedef int (*png_fn)(const gsp_image_t *, gsp_surface_t *, void **);
        if (!gsp_codec_png_provider) { rc = -13; goto fail; }
        rc = ((png_fn)gsp_codec_png_provider[1])(img, ws.scaled ? &ws.surface : dst, &ws.png);
        if (rc) goto fail;
    }
    if (ws.scaled || ws.jpeg || ws.png) {
        codec_workspace_t *owned = malloc(sizeof(ws));
        if (!owned) { rc = -11; goto fail; }
        *owned = ws;
        *out_ws = owned;
    }
    return 0;
fail:
    codec_workspace_clear(&ws);
    return rc;
}

void gsp_codec_image_cache_release(void *ctx, void *ws);

int gsp_codec_image_cache_decode(gsp_codec_stats_t *stats, gsp_image_t *img,
                                 gsp_surface_t *dst)
{
    if (!img || !dst || !dst->buf) return -1;
    gsp_surface_t local = *dst;
    int owned = (uint8_t)dst->_32 != 1;
    int rc;
    if (owned) {
        rc = gsp_codec_image_cache_prepare(stats, img, dst, 0, &local._28_ptr);
        if (rc == -11) rc = gsp_codec_image_cache_prepare(stats, img, dst, 1, &local._28_ptr);
        if (rc) return rc;
    }
    codec_workspace_t *ws = local._28_ptr;
    _Alignas(8) uint32_t blob[32] = {0};
    uint32_t *raw = stats ? blob : NULL;
    rc = codec_image_cache_decode_with_stats(raw, img, &local);
    if (rc == -11 && ws && ws->retry) {
        /* Keep the borrowed workspace address stable across a mode switch. */
        codec_workspace_clear(ws);
        void *replacement = NULL;
        rc = gsp_codec_image_cache_prepare(stats, img, dst, 1, &replacement);
        codec_workspace_t *next = replacement;
        if (!rc && next && next->scratch) {
            *ws = *next;
            free(next);
            rc = codec_image_cache_decode_with_stats(raw, img, &local);
        } else {
            gsp_codec_image_cache_release(NULL, next);
            if (!rc) rc = -11;
        }
    }
    if (stats) gsp_codec_stats_merge_part_0(stats, blob);
    if (owned) gsp_codec_image_cache_release(NULL, ws);
    return rc;
}

/* ================================================================== */
/* REBUILT SECTION (restored from ref objdump after edit accident)     */
/* ================================================================== */

/* decoded_pixel_bytes — ref-exact branch order (13 insns, 0x26).
 * Kept noinline: ref call sites reach it via PLT (out-of-line). */
static __attribute__((noinline)) int decoded_pixel_bytes(int fmt)
{
    if ((unsigned)fmt > 3u) {
        return (fmt == 7) ? 2 : 0;
    }
    if ((unsigned)fmt > 1u) {
        return 4;
    }
    return (fmt != 0) ? 3 : 2;
}

/* stats helpers ----------------------------------------------------- */

/* 64-bit accumulate into counters[] u64 pair (sub/sltu carry chain). */
static void stats_u64_add(uint32_t *st, long slot, uint64_t v)
{
    uint32_t lo = (uint32_t)v;
    uint32_t hi = (uint32_t)(v >> 32);
    uint32_t old = st[slot];
    st[slot] = old + lo;
    st[slot + 1] += (old + lo < old) + hi;
}

void gsp_codec_stats_accumulator_init(gsp_codec_stats_t *st)
{
    if (st == NULL) {
        return;
    }
    *(uint8_t *)st = 0;
    memset(st->counters, 0, 128);
}

static __attribute__((noinline)) void gsp_codec_stats_merge_part_0(gsp_codec_stats_t *dst, const uint32_t *blob)
{
    uint32_t *c = dst->counters;
    portENTER_CRITICAL(&s_codec_stats_lock);
    /* u64 carry pairs at k = 2,4,6,8,22,28 (all 8-byte aligned); k=1 and k=27 are
     * never merged (blob[1]/blob[27] are not read either). */
    c[0] += blob[0];
    *(uint64_t *)&c[2] += *(const uint64_t *)&blob[2];
    c[12] += blob[12];
    c[13] += blob[13];
    c[14] += blob[14];
    c[15] += blob[15];
    c[16] += blob[16];
    c[17] += blob[17];
    c[18] += blob[18];
    c[19] += blob[19];
    c[20] += blob[20];
    c[21] += blob[21];
    *(uint64_t *)&c[4] += *(const uint64_t *)&blob[4];
    *(uint64_t *)&c[6] += *(const uint64_t *)&blob[6];
    *(uint64_t *)&c[8] += *(const uint64_t *)&blob[8];
    c[10] += blob[10];
    c[11] += blob[11];
    *(uint64_t *)&c[22] += *(const uint64_t *)&blob[22];
    c[24] += blob[24];
    c[25] += blob[25];
    c[26] += blob[26];
    *(uint64_t *)&c[28] += *(const uint64_t *)&blob[28];
    c[30] += blob[30];
    c[31] += blob[31];
    portEXIT_CRITICAL(&s_codec_stats_lock);
}

void gsp_codec_stats_merge(gsp_codec_stats_t *dst, const uint32_t *src)
{
    if (dst == NULL) {
        return;
    }
    if (src == NULL) {
        return;
    }
    /* ref: tail-jump into part.0; part.0 leaves dst in a0 (its store loop
     * indexes through a0 and the exit-lock is a tail call that does not
     * touch a0), so dst is the emergent return value. */
    gsp_codec_stats_merge_part_0(dst, src);
}


void *gsp_codec_stats_snapshot(gsp_codec_stats_t *src, void *out)
{
    /* ref: out==NULL passes src through unchanged (a0 untouched); the
     * success and src==NULL paths differ in their tail value. */
    if (out == NULL) {
        return src;
    }
    memset(out, 0, 128);
    if (src == NULL) {
        return out;
    }
    portENTER_CRITICAL(&s_codec_stats_lock);
    uint32_t *o = (uint32_t *)out;
    const uint32_t *s = &src->counters[0];
    for (int k = 0; k < 32; k += 4) {
        uint32_t a = s[k + 0];
        uint32_t b = s[k + 1];
        uint32_t c = s[k + 2];
        uint32_t d = s[k + 3];
        o[k + 0] = a;
        o[k + 1] = b;
        o[k + 2] = c;
        o[k + 3] = d;
    }
    portEXIT_CRITICAL(&s_codec_stats_lock);
    /* ref (dual-core s31/p4/h4): explicit `return &s_codec_stats_lock` — the
     * lock address is kept live across the copy loop and moved into a0 right
     * before the tail-jump to vPortExitCriticalMultiCore(lock).
     * ref (single-core c2/c3/c5/c6): the lock variable is eliminated entirely
     * (no lock symbol in the object) and the success path materialises no
     * return value, so a0 is whatever the copy loop last loaded. No single
     * source shape reproduces both (verified: `return out` breaks the
     * dual-core return, `return &lock` keeps the lock on single-core). We
     * match the dual-core shape; on single-core the only deviation is that
     * the unused 8-byte lock survives. No archive caller reads this value. */
    return (void *)&s_codec_stats_lock;
}


/* scaler family ------------------------------------------------------ */

/* 9.8 fixed-point Bresenham coordinate for one output pixel. */
long gsp_codec_scale_coordinate(long dst_span, long src_span, long q_num)
{
    /* ref shape: single __udivdi3, no remainder check.  9.8 fixed-point
     * coordinate = ((dst<<9 + 256) * q) / (src << 1), floored at 128 and
     * then biased by -128; clamped to the last source pixel (src-1)<<8. */
    uint32_t n = ((uint32_t)dst_span << 9) + 256u;
    uint64_t q = (uint64_t)n * (uint32_t)q_num / (uint64_t)((uint32_t)src_span << 1);
    if (q < 128u) {
        q = 128;
    }
    q -= 128;
    return (q > (uint64_t)((uint32_t)(src_span - 1) << 8)) ? (long)((uint32_t)(src_span - 1) << 8) : (long)q;
}


/* Horizontal bilinear row scaler.  w1 = vertical weight of s1 row
 * (0..256); horizontal DDA q=(sw<<9)/(w<<1), clamped to last src px. */
void gsp_codec_scale_row(uint8_t *dst, long w, const uint8_t *s0,
                         const uint8_t *s1, long sw, long w1, long fmt)
{
    /* Horizontal bilinear.  w1 = vertical weight of row s1 (0..256), row s0
     * gets (256 - w1).  Position DDA is in the sw domain: step = (sw<<9)/(w<<1)
     * with a half-pixel start ((sw<<8)/(w<<1)). */
    if (w == 0) { return; }
    uint32_t step = (uint32_t)w << 1;
    uint32_t q = ((uint32_t)sw << 9) / step;
    uint32_t r = ((uint32_t)sw << 9) % step;
    uint32_t pos = ((uint32_t)sw << 8) / step;
    uint32_t frac = ((uint32_t)sw << 8) % step;
    uint32_t lim = (uint32_t)(sw - 1) << 8;
    uint32_t wA = 256u - (uint32_t)w1;
    uint32_t w1u = (uint32_t)w1;
    if (fmt == 0) {
        uint16_t *d = (uint16_t *)dst;
        long i = 0;
        do {
            uint32_t v = (pos - 128u) & (0u - (uint32_t)(pos >= 128u));
            if (v > lim) { v = lim; }
            uint32_t f = v & 0xffu;
            uint32_t x = v >> 8;
            uint32_t x1 = x + 1;
            if (x1 >= (uint32_t)sw) { x1 = x; }
            uint16_t c00 = ((const uint16_t *)s0)[x];
            uint16_t c01 = ((const uint16_t *)s0)[x1];
            uint16_t c10 = ((const uint16_t *)s1)[x];
            uint16_t c11 = ((const uint16_t *)s1)[x1];
            uint16_t out;
            if (c01 == c00 && c11 == c00 && c10 == c00) {
                out = c00;
            } else {
                uint32_t r00 = c00 >> 11, g00 = (c00 >> 5) & 63, b00 = c00 & 31;
                uint32_t r01 = c01 >> 11, g01 = (c01 >> 5) & 63, b01 = c01 & 31;
                uint32_t r10 = c10 >> 11, g10 = (c10 >> 5) & 63, b10 = c10 & 31;
                uint32_t r11 = c11 >> 11, g11 = (c11 >> 5) & 63, b11 = c11 & 31;
                uint32_t fr = 256u - f;
                uint32_t wAf = wA * fr, wAfr = wA * f, w1f = w1u * fr, w1fr = w1u * f;
                uint32_t rr = r00 * wAf + r01 * wAfr + r10 * w1f + r11 * w1fr;
                uint32_t gg = g00 * wAf + g01 * wAfr + g10 * w1f + g11 * w1fr;
                uint32_t bb = b00 * wAf + b01 * wAfr + b10 * w1f + b11 * w1fr;
                out = (uint16_t)(((rr >> 16) << 11) | ((gg >> 16) << 5) | (bb >> 16));
            }
            d[i] = out;
            frac += r;
            pos += q;
            if (frac >= step) { frac -= step; pos++; }
        } while (++i < w);
        return;
    }
    /* fmt 1: RGB888, standard 4-point bilinear with 0x8000 rounding. */
    long i = 0;
    do {
        uint32_t v = (pos - 128u) & (0u - (uint32_t)(pos >= 128u));
        if (v > lim) { v = lim; }
        uint32_t f = v & 0xffu;
        uint32_t x = v >> 8;
        uint32_t x1 = x + 1;
        if (x1 >= (uint32_t)sw) { x1 = x; }
        const uint8_t *p00 = s0 + x * 3, *p01 = s0 + x1 * 3;
        const uint8_t *p10 = s1 + x * 3, *p11 = s1 + x1 * 3;
        if (p00[0] == p01[0] && p00[0] == p10[0] && p00[0] == p11[0] &&
            p00[1] == p01[1] && p00[1] == p10[1] && p00[1] == p11[1] &&
            p00[2] == p01[2] && p00[2] == p10[2] && p00[2] == p11[2]) {
            dst[0] = p00[0]; dst[1] = p00[1]; dst[2] = p00[2];
        } else {
            uint32_t fr = 256u - f;
            uint32_t wAf = wA * fr, wAfr = wA * f, w1f = w1u * fr, w1fr = w1u * f;
            uint32_t s0c = p00[0] * wAf + p01[0] * wAfr + p10[0] * w1f + p11[0] * w1fr;
            uint32_t s1c = p00[1] * wAf + p01[1] * wAfr + p10[1] * w1f + p11[1] * w1fr;
            uint32_t s2c = p00[2] * wAf + p01[2] * wAfr + p10[2] * w1f + p11[2] * w1fr;
            dst[0] = (uint8_t)((s0c + 0x8000u) >> 16);
            dst[1] = (uint8_t)((s1c + 0x8000u) >> 16);
            dst[2] = (uint8_t)((s2c + 0x8000u) >> 16);
        }
        dst += 3;
        frac += r;
        pos += q;
        if (frac >= step) { frac -= step; pos++; }
    } while (++i < w);
}

/* 9-arg software scaler (fmt on the stack = 9th arg).  Vertical DDA
 * weights rows, per-row gsp_codec_scale_row does the horizontal mix. */
long gsp_codec_scale_software(uint8_t *dstbuf, long dw, long dh, long dstride,
                              const uint8_t *srcbuf, long sw, long sh,
                              long srclen, uint8_t fmt)
{
    if (!dstbuf || !srcbuf || !dw || !dh || !sw || !sh) return -1;
    if (fmt > 1) return -13;
    if (!fmt && ((dstride | srclen) & 1)) return -1;
    uint32_t bpp = fmt ? 3u : 2u;
    if ((uint32_t)dstride < (uint32_t)dw * bpp ||
        (uint32_t)srclen < (uint32_t)sw * bpp) return -1;

    /* RGB888 strides are byte counts and can be odd. */
    scale_axis_t vertical = scale_axis(sh, dh);
    for (long y = 0; y < dh; ++y) {
        uint32_t v = scale_next(&vertical);
        uint32_t y0 = v >> 8;
        uint32_t y1 = y0 + 1 < (uint32_t)sh ? y0 + 1 : y0;
        gsp_codec_scale_row(dstbuf + (uint32_t)y * dstride, dw,
                            srcbuf + y0 * srclen, srcbuf + y1 * srclen,
                            sw, v & 255u, fmt);
    }
    return 0;
}

/* region decoder small fns ------------------------------------------- */

static int region_decoder_probe(const void *self, const gsp_image_t *img)
{
    if (img == NULL) {
        return 0;
    }
    unsigned codec = img->codec;
    if (codec > 9) {
        return -13;
    }
    return (((REGION_DECODABLE_MASK >> codec) & 1) - 1u) & 0xfffffff3u;
}

static void region_decoder_release(void *self, void **slotp)
{
    (void)self;
    if (slotp == NULL) {
        return;
    }
    free(*slotp);
    *slotp = NULL;
}

void gsp_codec_region_decoder(void *ctx)
{
    if (ctx == NULL) {
        return;
    }
    ((void **)ctx)[0] = (void *)region_decoder_probe;
    ((void **)ctx)[1] = (void *)region_decoder_decode;
    ((void **)ctx)[2] = (void *)region_decoder_release;
    ((uint32_t *)ctx)[3] = 0;
}

void gsp_codec_region_decoder_reuse(void *ctx, void *reuse)
{
    if (ctx == NULL) {
        return;
    }
    if (reuse == NULL) {
        return;
    }
    volatile uint32_t *w = (volatile uint32_t *)ctx;
    w[0] = 0; w[1] = 0; w[2] = 0; w[3] = 0; w[4] = 0; w[5] = 0; w[6] = 0;
    ((void **)reuse)[0] = (void *)region_decoder_probe;
    ((void **)reuse)[1] = (void *)reusable_region_decoder_decode;
    ((void **)reuse)[2] = (void *)reusable_region_decoder_release;
    ((void **)reuse)[3] = ctx;
}

void gsp_codec_region_decoder_context_deinit(void *ctx)
{
    if (ctx == NULL) {
        return;
    }
    free(((void **)ctx)[0]);
    free(((void **)ctx)[3]);
    volatile uint32_t *w = (volatile uint32_t *)ctx;
    w[0] = 0; w[1] = 0; w[2] = 0; w[3] = 0; w[4] = 0; w[5] = 0; w[6] = 0;
}

void reusable_region_decoder_release(void *self, void **slotp)
{
    if (self == NULL) {
        if (slotp != NULL) {
            *slotp = NULL;
        }
        return;
    }
    if (slotp == NULL) {
        return;
    }
    if (*slotp == ((void **)self)[0]) {
        ((uint8_t *)self)[8] = 0;
    }
    *slotp = NULL;
}

void gsp_codec_release_scratch(void)
{
    void **jpeg = (void **)gsp_codec_jpeg_provider;
    if (jpeg == NULL) {
        return;
    }
    void (*fn)(void) = (void (*)(void))jpeg[6];
    if (fn == NULL) {
        return;
    }
    fn();
}

int gsp_codec_decode_to_surface(const gsp_image_t *img, gsp_surface_t *dst)
{
    return decode_to_surface_with_stats(img, dst, NULL);
}

int gsp_codec_decode_region(const gsp_image_t *img,
                            const gsp_region_rect_t *rect, gsp_surface_t *dst)
{
    return gsp_codec_decode_region_resume(img, rect, dst, NULL);
}

void gsp_codec_image_cache_release(void *ctx, void *ws)
{
    (void)ctx;
    if (!ws) return;
    codec_workspace_clear(ws);
    free(ws);
}

/* resume path: checkpoint->slots[codec] dispatch (tail calls). */
int gsp_codec_decode_region_resume(const gsp_image_t *img,
                                   const gsp_region_rect_t *rect,
                                   gsp_surface_t *dst, void *checkpoint)
{
    if (rect == NULL || dst == NULL) {
        return -1;
    }
    if (img == NULL || img->buf == NULL || dst->buf == NULL) {
        return -1;
    }
    /* ref dispatch order: 8 -> (>8: 9, else W) -> 1 -> 5 -> W.  codec 8 is
     * rle16_a8 (not rle32); 9 is rle32. */
    switch (img->codec) {
    case 8:
        return gsp_codec_rle16_a8_decode_region(img, rect, dst, checkpoint);
    case 9:
        return gsp_codec_rle32_decode_region(img, rect, dst, checkpoint);
    case 1:
        return gsp_codec_rle16_decode_region(img, rect, dst, checkpoint);
    case 5:
        return gsp_codec_qoi_decode_region(img, rect, dst, checkpoint);
    default:
        /* ref .L245: ts -> esp_log(2, tag, "...codec=%u resource_id=%u\n", ts,
         * tag, img->codec, img->id) -> -13.  (printf is never referenced by
         * the archive object; the earlier printf shape was a recon error.) */
        static const char tag[] = "gsp_codec";
        esp_log(2, tag,
                "W (%lu) %s: No region decoder for codec: codec=%u resource_id=%u\n",
                (unsigned long)esp_log_timestamp(), tag, img->codec, img->id);
        return -13;
    }
}

/* animation patch view ------------------------------------------------ */

int gsp_codec_animation_patch_view(gsp_image_t *img, void *out)
{
    if (img == NULL) {
        return -1;
    }
    if (img->buf == NULL) {
        return -1;
    }
    if (img->len <= 3) {
        return -2;
    }
    uint32_t magic = *(const uint32_t *)img->buf;
    if (magic != 0x57415247u) { /* "GRAW" LE */
        img->codec = 5;
        return 0;
    }
    if (out == NULL) {
        return -6;
    }
    /* ref passes a stack scratch (sp+24) as the layout sink; `out` is only
     * NULL-checked, never written or read. */
    uint32_t layout[6];
    long rc = gsp_image_layout_compute(img->fmt, img->w, img->h, 1,
                                       img->fmt == 7, layout);
    if (rc != 0) {
        return -6;
    }
    /* ref never writes the out record back; it fills the image descriptor
     * from the layout: meta0=len, _20=layout[1] (row stride), _24=layout[4]
     * (plane offset) — exactly what the raw decode path consumes. */
    uint32_t *L = layout;
    if (img->len - 4 != L[5]) {
        return -6;
    }
    uint32_t len = img->len - 4;
    img->len = len;
    img->meta0 = len;
    img->buf = (uint8_t *)img->buf + 4;
    img->_20 = L[1];
    img->_24 = L[4];
    img->codec = 0;
    return 0;
}

/* checkpoint clock rebase --------------------------------------------- */

/* ref keeps this as a standalone local function (not inlined at its single
 * call site in region_decoder_decode). */
static __attribute__((noinline)) void checkpoint_clock_rebase(void *ckpt)
{
    /* Rank the eight valid timestamps against a snapshot before incrementing. */
    uint32_t *base = *(uint32_t **)((char *)ckpt + 12);
    uint32_t snap[8];
    uint32_t n = 0;
    for (int k = 0; k < 8; k++) {
        snap[k] = *(uint32_t *)((char *)base + 16 + 300 * k);
    }
    for (int k = 0; k < 8; k++) {
        uint8_t *e = (uint8_t *)base + 16 + 300 * k;
        if (e[11] == 0) {
            continue;
        }
        uint32_t cnt = 1;
        for (int j = 0; j < 8; j++) {
            uint8_t *f = (uint8_t *)base + 27 + 300 * j;
            if (f[0]) {
                cnt += (snap[j] < snap[k]);
            }
        }
        *(uint32_t *)e = cnt;
        if (n < cnt) {
            n = cnt;
        }
    }
    *(uint32_t *)((char *)ckpt + 16) = n;
}

/* workspace clear ------------------------------------------------------ */

static void codec_workspace_clear(codec_workspace_t *ws)
{
    if (ws->provider_owned && gsp_codec_jpeg_provider && gsp_codec_jpeg_provider[8]) {
        ((void (*)(gsp_surface_t *))gsp_codec_jpeg_provider[8])(&ws->surface);
    } else {
        gsp_image_buffer_free(ws->surface.buf);
    }
    if (ws->png) {
        ((void (*)(void *))gsp_codec_png_provider[2])(ws->png);
    }
    gsp_image_buffer_free(ws->scratch);
    memset(ws, 0, sizeof(*ws));
}


/* region_decoder_decode ------------------------------------------------ */

int region_decoder_decode(void *self, const gsp_image_t *img,
                          const gsp_region_rect_t *rect, region_result_t *out)
{
    (void)self;
    if (out == NULL) {
        return -1;
    }

    int rc = -1;
    void *buf = NULL;
    uint32_t layout[6] = {0};
    if (img == NULL) {
        goto done;
    }
    if (img->buf == NULL || rect == NULL || rect->w == 0 || rect->h == 0) {
        goto done;
    }

    int fmt = img->fmt;
    if (decoded_pixel_bytes(fmt) == 0) {
        rc = -13;
        goto done;
    }

    long rc2 = gsp_image_layout_compute(fmt, rect->w, rect->h, 1,
                                        img->sub == 3, layout);
    if (rc2 == -13) {
        rc = -13;
        goto done;
    }
    if (rc2 != 0) {
        rc = -11;
        goto done;
    }

    buf = malloc(layout[5]);
    if (buf == NULL) {
        rc = -11;
        goto done;
    }

    gsp_surface_t tmp = {
        .buf = buf,
        .size = layout[5],
        .stride = layout[1],
        .base_px = layout[4],
        .src = (uint8_t *)(uintptr_t)layout[3],
        .w = rect->w,
        .h = rect->h,
        .fmt = fmt,
        .sub = img->sub,
    };
    rc = gsp_codec_decode_region_resume(img, rect, &tmp, NULL);
    if (rc == 0) {
        out->buf = buf;
        out->size = layout[5];
        out->stride = layout[1];
        out->base_px = tmp.base_px;
        out->w = rect->w;
        out->h = rect->h;
        out->fmt = img->fmt;
        out->sub = img->sub;
        return 0;
    }

done:
    free(buf);
    memset(out, 0, 24);
    return rc;
}

/* reusable_region_decoder_decode --------------------------------------- */

int reusable_region_decoder_decode(void *self, const gsp_image_t *img,
                                   const gsp_region_rect_t *rect,
                                   region_result_t *out)
{
    region_context_t *ctx = self;
    if (!out) return -1;
    int rc = -1;
    if (!ctx || !img || !img->buf || !rect || ctx->busy || !rect->w || !rect->h) {
        goto fail;
    }
    rc = -13;
    if (!decoded_pixel_bytes(img->fmt)) goto fail;
    uint32_t layout[6];
    rc = gsp_image_layout_compute(img->fmt, rect->w, rect->h, 1, img->sub == 3, layout);
    if (rc) {
        if (rc != -13) rc = -11;
        goto fail;
    }
    if (ctx->capacity < layout[5]) {
        uint8_t *buf = realloc(ctx->buf, layout[5]);
        if (!buf) {
            rc = -11;
            goto fail;
        }
        ctx->buf = buf;
        ctx->capacity = layout[5];
    }
    *out = (region_result_t){
        .buf = ctx->buf, .size = layout[5], .stride = layout[1], .base_px = layout[4],
        .w = rect->w, .h = rect->h, .fmt = img->fmt, .sub = img->sub,
    };
    /* Once borrowed, even a failed resume needs the caller's release. */
    ctx->busy = 1;
    gsp_surface_t tmp = {
        .buf = out->buf, .size = out->size, .stride = out->stride, .base_px = out->base_px,
        .src = (uint8_t *)(uintptr_t)layout[3], .w = out->w, .h = out->h,
        .fmt = out->fmt, .sub = out->sub,
    };
    unsigned codec = img->codec;
    if (codec > 9 || !(REGION_DECODABLE_MASK & (1u << codec))) goto uncached;
    if (!ctx->slots) {
        uint32_t caps = heap_caps_get_total_size(REGION_CAP_SPIRAM) ? REGION_CAP_SPIRAM : REGION_CAP_INTERNAL;
        ctx->slots = heap_caps_calloc(1, REGION_SLOTS * sizeof(region_slot_t), caps | REGION_CAP_8BIT);
        if (!ctx->slots) goto uncached;
    }
    if (ctx->clock > UINT32_MAX - 2u) checkpoint_clock_rebase(ctx);

    region_slot_t *from = NULL, *to = NULL;
    uint32_t end = (uint32_t)rect->y + rect->h;
    for (unsigned i = 0; i < REGION_SLOTS; ++i) {
        region_slot_t *slot = &ctx->slots[i];
        if (!slot->valid || slot->buf != img->buf || slot->len != img->len ||
            slot->id != img->id || slot->src != img->src || slot->w != img->w ||
            slot->h != img->h || slot->codec != codec || slot->fmt != img->fmt ||
            slot->sub != img->sub) continue;
        uint16_t row = slot->state.row;
        if (row <= rect->y && (!from || row > from->state.row)) from = slot;
        if (row == end) to = slot;
        if (to && from && from->state.row == rect->y) break;
    }
    /* Never evict the checkpoint we are about to copy. */
    if (!to) {
        for (unsigned i = 0; i < REGION_SLOTS; ++i) {
            region_slot_t *slot = &ctx->slots[i];
            if (!slot->valid) {
                to = slot;
                break;
            }
            if (slot != from && (!to || slot->stamp < to->stamp)) to = slot;
        }
    }
    ctx->clock += 2;
    if (from) {
        if (codec == 5) to->state = from->state;
        else memcpy(&to->state, &from->state, 36);
        from->stamp = ctx->clock - 1;
        ++ctx->hits;
    } else {
        to->state.row = 0;
        if (rect->y) ++ctx->misses;
    }
    to->buf = img->buf;
    to->len = img->len;
    to->id = img->id;
    to->src = img->src;
    to->w = img->w;
    to->h = img->h;
    to->codec = codec;
    to->fmt = img->fmt;
    to->sub = img->sub;
    to->valid = 0;
    rc = gsp_codec_decode_region_resume(img, rect, &tmp, &to->state);
    if (!rc) {
        to->valid = 1;
        to->stamp = ctx->clock;
    }
    return rc;

uncached:
    return gsp_codec_decode_region_resume(img, rect, &tmp, NULL);
fail:
    memset(out, 0, sizeof(*out));
    return rc;
}
