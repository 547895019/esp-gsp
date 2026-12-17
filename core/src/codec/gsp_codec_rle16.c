/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */

/*
 * gsp_codec_rle16.c.obj reconstruction (prebuilt esp32s31, gcc 15.2.0 -O2).
 *
 * RLE16 stream: a row-major 16-bit sample tape of the WHOLE image.
 *
 *   token < 0x80  : raw run — (token & 127) + 1 samples follow verbatim
 *                   (2 bytes each, little-endian).
 *   token >= 0x80 : inline run — 3-byte token [tok][value_lo][value_hi],
 *                   the 16-bit value repeats (token & 127) + 1 times.
 *
 * The walk keeps a 16-byte context so a run may span calls.  Tokens are
 * consumed lazily: on fetch the cursor is parked right past the token
 * byte (src_pos = token + 1), a raw run's cursor advances by take*2 as
 * samples are handed over, and an inline run parks the cursor behind the
 * value bytes (token + 3) since the value is cached.  That is what lets
 * rle16_decode_area tile every source row to exactly iw samples via the
 * skip(NULL) / decode(cursor) / flush(margin, NULL) call pattern.
 */

#include "gsp_codec_priv.h"

typedef struct {
    uint32_t src_pos;   /* @0  — byte cursor into the src stream */
    uint32_t samples;   /* @4  — samples reserved (per token, on fetch) */
    uint32_t run_word;  /* @8  — inline-run value, little-endian 16-bit */
    uint8_t  run_left;  /* @12 — samples left in the current run */
    uint8_t  run_solid; /* @13 — 1 = inline-value token, 0 = raw run */
    uint16_t _pad14;
} rle16_walk_t;         /* 16 bytes */

/* Resume block appended by the area decoder: u16 row state + walk ctx. */
struct rle16_resume {
    uint16_t     row;   /* source rows already consumed by earlier calls */
    uint16_t     _pad;
    rle16_walk_t ctx;   /* +4 .. +19 */
};

static int rle_walk(rle16_walk_t *ctx, const uint8_t *src, uint32_t src_len,
                    uint32_t total, uint32_t count, uint8_t *dst)
{
    if (count == 0) {
        return 0;
    }

    while (count) {
        uint8_t  run_left = ctx->run_left;
        uint32_t take = count;

        if (run_left == 0) {
            uint32_t sp = ctx->src_pos;
            if (sp >= src_len) {
                return -2;
            }
            uint8_t tok = src[sp];
            ctx->src_pos = sp + 1;          /* raw baseline; inline corrects */
            uint32_t run = (uint32_t)(tok & 127) + 1;
            uint32_t samples = ctx->samples + run;
            if (total < samples) {
                return -6;
            }
            ctx->run_solid = tok >> 7;
            if (tok & 0x80) {
                if (src_len < sp + 3) {
                    return -2;
                }
                ctx->run_word = (uint32_t)src[sp + 1] |
                                ((uint32_t)src[sp + 2] << 8);
                ctx->src_pos = sp + 3;
            } else {
                if (src_len < sp + 1 + run * 2) {
                    return -2;
                }
            }
            ctx->samples  = samples;
            run_left      = (uint8_t)run;
            ctx->run_left = run_left;
        }
        if (take > run_left) {
            take = run_left;
        }

        if (dst != NULL) {
            if (ctx->run_solid != 0) {
                uint32_t word = ctx->run_word;
                for (uint32_t i = 0; i < take; i++) {
                    *dst++ = (uint8_t)word;         /* low byte */
                    *dst++ = (uint8_t)(word >> 8);  /* high byte */
                }
                ctx->run_left = run_left - (uint8_t)take;
                count -= take;
                continue;
            }
            memcpy(dst, src + ctx->src_pos, take * 2);
            dst += take * 2;
        }
        if (ctx->run_solid == 0) {
            ctx->src_pos += take * 2;
        }
        ctx->run_left = run_left - (uint8_t)take;
        count -= take;
    }
    return 0;
}

static int rle16_decode_area(const gsp_image_t *img, uint16_t x, uint16_t y,
                             const gsp_surface_t *dst, void *resume_v)
{
    struct rle16_resume *resume = (struct rle16_resume *)resume_v;
    rle16_walk_t local_ctx = {0, 0, 0, 0, 0, 0};
    uint16_t row = 0;
    uint32_t total;
    uint32_t margin;
    uint32_t skip;
    uint8_t *cursor;
    uint32_t next_skip;
    uint32_t count;
    uint32_t r = 0;
    int ret = 0;
    rle16_walk_t *ctx;

    if (img->fmt != 0 || img->sub != 0 || dst->fmt != 0) {
        goto log_mismatch;
    }
    if (dst->w == 0) {
        goto log_mismatch;
    }
    if (dst->h == 0) {
        goto log_mismatch;
    }
    if (img->w == 0) {
        goto log_mismatch;
    }
    if (img->h == 0) {
        goto log_mismatch;
    }
    if (img->w < (uint32_t)x + dst->w) {
        goto log_mismatch;
    }
    if (img->h < (uint32_t)y + dst->h) {
        goto log_mismatch;
    }
    if (dst->stride < (uint32_t)dst->w * 2) {
        goto log_mismatch;
    }
    if (dst->size < (uint32_t)dst->w * 2) {
        goto log_mismatch;
    }
    if (dst->h != 1 &&
        (dst->size - (uint32_t)dst->w * 2) / (dst->h - 1) < dst->stride) {
        goto log_mismatch;
    }

    if (resume != NULL) {
        row = *(const uint16_t *)resume;
        if (y < row) {
            return -1; /* silent */
        }
        ctx = (rle16_walk_t *)((uint8_t *)resume + 4);
        if (row == 0) {
            ctx->src_pos   = 0;
            ctx->samples   = 0;
            ctx->run_word  = 0;
            ctx->run_left  = 0;
            ctx->run_solid = 0;
        }
    } else {
        ctx = &local_ctx;
    }

    total    = (uint32_t)img->h * img->w;
    margin   = (uint32_t)img->w - ((uint32_t)x + dst->w);
    skip     = (uint32_t)(y - row) * img->w + x;
    next_skip = (uint32_t)x + margin;  /* rows after the first skip this much */
    count    = dst->w;
    cursor   = dst->buf;

    do {
        ret = rle_walk(ctx, img->buf, img->len, total, skip, NULL);
        if (ret == 0) {
            ret = rle_walk(ctx, img->buf, img->len, total, count, cursor);
            if (ret == 0) {
                r++;
                cursor += dst->stride;
                skip = next_skip;
                continue;
            }
        }
        goto stream_err;
    } while (r != dst->h);

    /* Flush the remainder of the last source row (dst == NULL). */
    ret = rle_walk(ctx, img->buf, img->len, total, margin, NULL);
    if (ret != 0) {
        goto stream_err;
    }
    if (resume != NULL) {
        *(uint16_t *)resume = (uint16_t)(dst->h + y);
    }
    return 0;

stream_err:
    esp_log(1, "gsp_codec_rle16",
            "E (%lu) %s: Invalid RLE16 stream: id=%u error=%d\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle16",
            img->id, (unsigned int)ret);
    return ret;

log_mismatch:
    esp_log(1, "gsp_codec_rle16",
            "E (%lu) %s: Destination mismatch: id=%u\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle16", img->id);
    return -1;
}

int gsp_codec_rle16_decode(const gsp_image_t *img, const gsp_surface_t *dst)
{
    if (img->w != dst->w || img->h != dst->h) {
        esp_log(1, "gsp_codec_rle16",
                "E (%lu) %s: Destination mismatch: id=%u\n",
                (unsigned long)esp_log_timestamp(), "gsp_codec_rle16", img->id);
        return -1;
    }
    return rle16_decode_area(img, 0, 0, dst, NULL);
}

int gsp_codec_rle16_decode_region(const gsp_image_t *img,
                                  const gsp_region_rect_t *rect,
                                  const gsp_surface_t *dst, void *resume)
{
    if (rect == NULL) {
        return -1;
    }
    if (dst->w != rect->w || dst->h != rect->h) {
        return -1;
    }
    return rle16_decode_area(img, rect->x, rect->y, dst, resume);
}
