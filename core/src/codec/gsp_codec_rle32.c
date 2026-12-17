/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */

/*
 * gsp_codec_rle32.c.obj reconstruction (prebuilt esp32s31, gcc 15.2.0 -O2).
 *
 * RLE32 stream: a row-major 32-bit-sample tape of the WHOLE image.
 *
 *   token < 0x80  : raw run — (token & 127) + 1 samples follow verbatim
 *                   (4 bytes each, unsigned).
 *   token >= 0x80 : inline run — 5-byte token [tok][u32 value], the value
 *                   repeats (token & 127) + 1 times.
 *
 * Walk semantics mirror the RLE16 walk with two differences: the cursor is
 * parked at token + 5 behind an inline value, and each hand-off stores the
 * low `bpp` bytes of a sample while the stream cursor still advances 4
 * bytes per raw sample (raw bpp==4 is a straight memcpy).
 */

#include "gsp_codec_priv.h"

typedef struct {
    uint32_t src_pos;   /* @0  — byte cursor into the src stream */
    uint32_t samples;   /* @4  — samples reserved (per token, on fetch) */
    uint32_t run_word;  /* @8  — inline-run u32 value */
    uint8_t  run_left;  /* @12 — samples left in the current run */
    uint8_t  run_solid; /* @13 — 1 = inline-value token, 0 = raw run */
    uint16_t _pad14;
} rle32_walk_t;         /* 16 bytes */

/* Resume block appended by the area decoder: u16 row state + walk ctx. */
struct rle32_resume {
    uint16_t     row;   /* source rows already consumed by earlier calls */
    uint16_t     _pad;
    rle32_walk_t ctx;   /* +4 .. +19 */
};

__attribute__((noinline))
static int gsp_codec_rle_walk(rle32_walk_t *ctx, const uint8_t *src,
                              uint32_t src_len, uint32_t total, uint32_t count,
                              uint8_t *dst, unsigned bpp)
{
    if (count == 0) {
        return 0;
    }
    while (count != 0) {
        uint8_t run_left = ctx->run_left;
        uint32_t take = count;

        if (run_left == 0) {
            uint32_t sp = ctx->src_pos;
            if (sp >= src_len) {
                return -2;
            }
            uint8_t tok = src[sp];
            ctx->src_pos = sp + 1;          /* raw baseline; inline corrects */
            uint32_t run = (uint32_t)(tok & 127u) + 1u;
            uint32_t samples = ctx->samples + run;
            if (total < samples) {
                return -6;
            }
            ctx->run_solid = (uint8_t)(tok >> 7);
            if ((int8_t)tok < 0) {
                if (src_len < sp + 5) {
                    return -2;
                }
                ctx->run_word = *(const uint32_t *)(src + sp + 1);
                ctx->src_pos = sp + 5;
            } else {
                if (src_len < sp + 1 + run * 4) {
                    return -2;
                }
            }
            ctx->samples  = samples;
            run_left = (uint8_t)run;
        }
        if (take > run_left) {
            take = run_left;
        }

        if (dst != NULL) {
            const uint32_t word = ctx->run_word;
            uint8_t *p = dst;
            uint32_t i;
            if (ctx->run_solid != 0) {
                if (bpp == 1) {
                    dst = memset(dst, (uint8_t)word, (size_t)take);
                    i = take;
                } else if (bpp == 2) {
                    for (i = 0; i < take; i++) {
                        p[0] = (uint8_t)word;
                        p[1] = (uint8_t)(word >> 8);
                        p += 2;
                    }
                } else if (bpp == 3) {
                    if (take != 0) {
                        p[0] = (uint8_t)word;
                        p[1] = (uint8_t)(word >> 8);
                        p[2] = (uint8_t)(word >> 16);
                        p += 3;
                    }
                    for (i = 1; i < take; i++) {
                        p[0] = (uint8_t)word;
                        p[1] = (uint8_t)(word >> 8);
                        p[2] = (uint8_t)(word >> 16);
                        p += 3;
                    }
                } else {
                    if (take != 0) {
                        p[0] = (uint8_t)word;
                        p[1] = (uint8_t)(word >> 8);
                        p[2] = (uint8_t)(word >> 16);
                        p[3] = (uint8_t)(word >> 24);
                        p += 4;
                    }
                    for (i = 1; i < take; i++) {
                        p[0] = (uint8_t)word;
                        p[1] = (uint8_t)(word >> 8);
                        p[2] = (uint8_t)(word >> 16);
                        p[3] = (uint8_t)(word >> 24);
                        p += 4;
                    }
                }
            } else {
                const uint8_t *w = src + ctx->src_pos;
                if (bpp == 4) {
                    memcpy(dst, w, (size_t)take * 4);
                } else {
                    for (i = 0; i < take; i++) {
                        p[0] = w[0];
                        p[1] = w[1];
                        if (bpp == 2) {
                            p += 2;
                        } else {
                            p[2] = w[2];
                            p += 3;
                        }
                        w += 4;
                    }
                }
            }
            dst += (size_t)take * bpp;
        }
        if (ctx->run_solid == 0) {
            ctx->src_pos += take * 4;   /* stream cursor: 4B per raw sample */
        }
        run_left = (uint8_t)(run_left - (uint8_t)take);
        ctx->run_left = run_left;
        count -= take;
    }
    return 0;
}

static int rle32_decode_area(const gsp_image_t *img, const gsp_region_rect_t *rect,
                             const gsp_surface_t *dst, void *resume_v)
{
    struct rle32_resume *resume = (struct rle32_resume *)resume_v;
    rle32_walk_t local_ctx = {0, 0, 0, 0, 0, 0};
    rle32_walk_t *ctx      = &local_ctx;
    uint32_t bpp;
    uint32_t w;
    uint32_t h;
    uint32_t total;
    uint32_t margin;
    uint32_t skip;
    uint32_t next_skip;
    uint8_t *cursor;
    uint32_t r = 0;
    int ret;
    uint16_t row = 0;

    if (img == NULL || dst == NULL || rect == NULL) {
        return -1;
    }
    if (img->buf == NULL) {
        return -1;
    }
    if (dst->buf == NULL) {
        return -1;
    }
    if (img->fmt != dst->fmt) {
        return -1;
    }
    if (img->sub != dst->sub) {
        return -1;
    }
    w = rect->w;
    if (w == 0) {
        return -1;
    }
    h = rect->h;
    if (h == 0) {
        return -1;
    }
    /* Format gate: only fmt 1 / 2 / 3 are supported. */
    if ((unsigned)(dst->fmt - 1) > 2u) {
        goto unsupported;
    }
    bpp = 3u + (uint32_t)((unsigned)(dst->fmt - 2) < 2u);
    if (w != dst->w || h != dst->h) {
        goto log_mismatch;
    }
    if (img->w == 0) {
        goto log_mismatch;
    }
    if (img->h == 0) {
        goto log_mismatch;
    }
    if (img->w < (uint32_t)rect->x + w) {
        goto log_mismatch;
    }
    if (img->h < (uint32_t)rect->y + h) {
        goto log_mismatch;
    }
    if (dst->stride < (uint32_t)w * bpp) {
        goto log_mismatch;
    }
    uint64_t rows = (uint64_t)dst->stride * (uint32_t)(h - 1);
    if (rows >> 32 != 0) {
        return -1; /* silent */
    }
    if (dst->size < (uint32_t)w * bpp) {
        return -1; /* silent */
    }
    if (dst->size - (uint32_t)w * bpp < (uint32_t)rows) {
        return -1; /* silent */
    }

    if (resume != NULL) {
        row = *(const uint16_t *)resume;
        ctx = (rle32_walk_t *)((uint8_t *)resume + 4);
    }
    if (row == 0) {
        *(rle32_walk_t *)ctx = local_ctx;
    } else if ((uint32_t)rect->y < row) {
        return -1; /* silent */
    }

    total    = (uint32_t)img->h * img->w;
    margin   = (uint32_t)img->w - ((uint32_t)rect->x + w);
    skip     = (uint32_t)(rect->y - row) * img->w + rect->x;
    next_skip = (uint32_t)rect->x + margin;
    cursor   = dst->buf;

    do {
        ret = gsp_codec_rle_walk(ctx, img->buf, img->len, total, skip, NULL,
                                 bpp);
        if (ret != 0) {
            goto stream_err;
        }
        ret = gsp_codec_rle_walk(ctx, img->buf, img->len, total, w, cursor,
                                 bpp);
        if (ret != 0) {
            goto stream_err;
        }
        r++;
        cursor += dst->stride;
        skip = next_skip;
    } while (r < h);

    ret = gsp_codec_rle_walk(ctx, img->buf, img->len, total, margin, NULL,
                             bpp);
    if (ret != 0) {
        goto stream_err;
    }
    if (resume != NULL) {
        *(uint16_t *)resume = (uint16_t)(rect->y + rect->h);
    }
    return 0;

stream_err:
    esp_log(1, "gsp_codec_rle32",
            "E (%lu) %s: Invalid RLE32 stream: id=%u error=%d\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle32",
            img->id, (unsigned int)ret);
    return ret;

log_mismatch:
    esp_log(1, "gsp_codec_rle32",
            "E (%lu) %s: Destination mismatch: id=%u\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle32", img->id);
    return -1;

unsupported:
    esp_log(1, "gsp_codec_rle32",
            "E (%lu) %s: Unsupported RLE32 pixel format: id=%u fmt=%u\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle32",
            img->id, (unsigned int)dst->fmt);
    return -13;
}

int gsp_codec_rle32_decode(const gsp_image_t *img, const gsp_surface_t *dst)
{
    gsp_region_rect_t rect;

    if (img == NULL) {
        return -1;
    }
    *(uint32_t *)&rect.x = 0; /* x = y = 0 */
    *(uint32_t *)&rect.w = *(const uint32_t *)((const uint8_t *)img + 28);
    return rle32_decode_area(img, &rect, dst, NULL);
}

int gsp_codec_rle32_decode_region(const gsp_image_t *img,
                                  const gsp_region_rect_t *rect,
                                  const gsp_surface_t *dst, void *resume)
{
    return rle32_decode_area(img, rect, dst, resume);
}
