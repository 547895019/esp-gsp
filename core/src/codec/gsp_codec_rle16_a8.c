/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */

/*
 * gsp_codec_rle16_a8.c.obj reconstruction (prebuilt esp32s31, gcc 15.2.0 -O2).
 *
 * RLE16_A8 (codec 8: img->fmt == 7, img->sub == 3) carries ONE RLE16 stream
 * that is decoded TWICE into two interleaved planes of the same surface:
 *
 *   colour plane — 2 bytes per sample, decoded by the stock
 *       gsp_codec_rle16_decode_region() against a local gsp_image_t copy
 *       whose stream starts at img->buf + 4 (codec rewritten to 1, fmt to 0).
 *       Its walk state lives in the shared resume block at +4.
 *
 *   alpha plane  — 1 byte per sample (the low byte of each 16-bit sample),
 *       decoded by a local walk over the SAME stream (buf + 4 .. len).
 *       Its walk state lives in the shared resume block at +20.  Rows are
 *       tiled exactly like rle32_decode_area: skip(NULL) → row(cursor) →
 *       margin(NULL), with dst->buf + base_px as the alpha base and
 *       dst->w as the alpha row stride.  dst->src, when non-NULL, carries
 *       the plane span (samples) and replaces dst->w in the size gate.
 *
 * Resume block (36B, zeroed by the region-decoder driver before first use):
 *   @0  u16 row      — source rows already consumed by earlier calls
 *   @4  rle16_walk_t — colour walk state (consumed by the nested stock call)
 *   @20 rle16_walk_t — alpha walk state (this CU's own walk)
 */

#include "gsp_codec_priv.h"

/* rle16 walk state — same 16B layout as gsp_codec_rle16.c */
typedef struct {
    uint32_t src_pos;   /* @0 */
    uint32_t samples;   /* @4 */
    uint32_t run_word;  /* @8 */
    uint8_t  run_left;  /* @12 */
    uint8_t  run_solid; /* @13 */
    uint16_t _pad14;
} a8_walk_t;            /* 16 bytes */

typedef struct {
    uint16_t  row;      /* @0  */
    uint16_t  _pad2;
    a8_walk_t colour;   /* @4  */
    a8_walk_t alpha;    /* @20 */
} a8_resume_t;          /* 36 bytes */

int gsp_codec_rle16_decode_region(const gsp_image_t *img,
                                  const gsp_region_rect_t *rect,
                                  const gsp_surface_t *dst, void *resume);

/* ------------------------------------------------------------------ */
/* alpha walk — same token grammar as the colour walk, 1 byte out.     */
/* ------------------------------------------------------------------ */

static inline int a8_walk(a8_walk_t *ctx, const uint8_t *src, uint32_t src_len,
                   uint32_t total, uint32_t count, uint8_t *dst)
{
    if (count == 0) {
        return 0;
    }

    while (count) {
        uint8_t  run_left = ctx->run_left;
        uint32_t take     = count;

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
            ctx->samples = samples;
            run_left = (uint8_t)run;
        }
        if (take > run_left) {
            take = run_left;
        }

        if (dst != NULL) {
            if (ctx->run_solid != 0) {
                memset(dst, (uint8_t)ctx->run_word, (size_t)take);
            } else {
                memcpy(dst, src + ctx->src_pos, (size_t)take);
            }
            dst += take;
        }
        if (ctx->run_solid == 0) {
            ctx->src_pos += take * 2;       /* stream cursor: 2B per sample */
        }
        run_left = (uint8_t)(run_left - (uint8_t)take);
        ctx->run_left = run_left;
        count -= take;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* region decode: gates, dual-plane decode.                            */
/* ------------------------------------------------------------------ */

__attribute__((noinline))
int gsp_codec_rle16_a8_decode_region(const gsp_image_t *img,
                                     const gsp_region_rect_t *rect,
                                     const gsp_surface_t *dst, void *resume_v)
{
    a8_resume_t  *resume = (a8_resume_t *)resume_v;
    a8_walk_t     local_alpha = {0, 0, 0, 0, 0, 0};
    gsp_image_t   colour_img;
    gsp_surface_t colour_dst;
    uint32_t      bpp;
    uint32_t      w;
    uint32_t      h;
    uint32_t      total;
    uint32_t      margin;
    uint32_t      skip;
    uint32_t      next_skip;
    uint32_t      r = 0;
    uint8_t      *alpha_base;
    uint8_t      *cursor;
    int           ret;
    a8_walk_t    *alpha;
    uint16_t      row = 0;

    if (img == NULL || dst == NULL || rect == NULL) {
        goto log_invalid;
    }
    if (img->buf == NULL || dst->buf == NULL) {
        goto log_invalid;
    }
    /* fmt 7 / sub 3 on both sides */
    if (img->fmt != 7 || img->sub != 3) {
        goto log_invalid;
    }
    if (dst->fmt != 7 || dst->sub != 3) {
        goto log_invalid;
    }
    w = rect->w;
    if (w == 0 || rect->h == 0) {
        goto log_invalid;
    }
    if (dst->w != w || dst->h != rect->h) {
        goto log_invalid;
    }
    if (img->w == 0 || img->h == 0) {
        goto log_invalid;
    }
    if (img->w < (uint32_t)rect->x + w) {
        goto log_invalid;
    }
    if (img->h < (uint32_t)rect->y + rect->h) {
        goto log_invalid;
    }
    if (img->len <= 4) {
        goto log_invalid;
    }

    /* alpha plane size gate: base_px + span*h bytes must fit dst->size */
    {
        uint32_t span = (dst->src != NULL) ? (uint32_t)(uintptr_t)dst->src : w;
        uint32_t h1   = (uint32_t)dst->h - 1u;
        uint64_t need = (uint64_t)dst->base_px + (uint64_t)span * h1 +
                        (uint64_t)w;
        uint64_t prod = (uint64_t)span * h1 + w;

        if (span < w || (prod >> 32) != 0 || dst->size < (uint32_t)prod ||
            dst->base_px > dst->size - (uint32_t)prod) {
            goto log_invalid;
        }
        (void)need;
    }

    if (resume != NULL) {
        row = resume->row;
        alpha = &resume->alpha;
        if (row == 0) {
            memset(alpha, 0, sizeof(*alpha));
        } else if ((uint32_t)rect->y < row) {
            return -1; /* silent */
        }
    } else {
        alpha = &local_alpha;
    }

    /* colour plane: stock rle16 region decoder over a shifted stream view */
    colour_img = *img;
    colour_img.buf   = img->buf + 4;
    colour_img.len   = img->len - 4;
    colour_img.codec = 1;
    colour_img.fmt   = 0;
    colour_img.sub   = 0;
    colour_dst       = *dst;
    colour_dst.base_px = 0;
    colour_dst.src     = NULL;
    colour_dst.fmt     = 0;
    colour_dst.sub     = 0;
    ret = gsp_codec_rle16_decode_region(&colour_img, rect, &colour_dst,
                                        (resume != NULL) ? &resume->colour
                                                         : NULL);
    if (ret != 0) {
        return ret;
    }

    total     = (uint32_t)img->h * img->w;
    margin    = (uint32_t)img->w - ((uint32_t)rect->x + w);
    skip      = (uint32_t)(rect->y - row) * img->w + rect->x;
    next_skip = (uint32_t)rect->x + margin;
    alpha_base = dst->buf + dst->base_px;
    cursor    = alpha_base;

    {
        const uint8_t *stream = img->buf + 4;
        uint32_t stream_len = img->len - 4;

        do {
            ret = a8_walk(alpha, stream, stream_len, total, skip, NULL);
            if (ret != 0) {
                goto stream_err;
            }
            ret = a8_walk(alpha, stream, stream_len, total, w, cursor);
            if (ret != 0) {
                goto stream_err;
            }
            r++;
            cursor += dst->w;
            skip = next_skip;
        } while (r < dst->h);

        ret = a8_walk(alpha, stream, stream_len, total, margin, NULL);
        if (ret != 0) {
            goto stream_err;
        }
    }

    if (resume != NULL) {
        resume->row = (uint16_t)(rect->y + rect->h);
    }
    return 0;

stream_err:
    esp_log(1, "gsp_codec_rle16_a8",
            "E (%lu) %s: Invalid RLE16_A8 alpha plane: id=%u\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle16_a8",
            img->id, (unsigned int)ret);
    return ret;

log_invalid:
    esp_log(1, "gsp_codec_rle16_a8",
            "E (%lu) %s: Invalid RLE16_A8 destination: id=%u\n",
            (unsigned long)esp_log_timestamp(), "gsp_codec_rle16_a8",
            img->id);
    return -1;
}

int gsp_codec_rle16_a8_decode(const gsp_image_t *img, const gsp_surface_t *dst)
{
    gsp_region_rect_t rect;

    if (img == NULL) {
        return -1;
    }
    rect.x = 0;
    rect.y = 0;
    rect.w = img->w;
    rect.h = img->h;
    return gsp_codec_rle16_a8_decode_region(img, &rect, dst, NULL);
}
