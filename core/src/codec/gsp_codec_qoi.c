/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 */

/*
 * gsp_codec_qoi.c.obj reconstruction (prebuilt esp32s31, gcc 15.2.0 -O2).
 *
 * The GSP QOI stream is a non-standard QOI variant: the header stays 14
 * bytes ("qoif" + BE32 w, BE32 h + channels + colourspace) but the token
 * space differs —
 *
 *   tok < 0x40      INDEX   palette[tok] (re-hashed after every sample)
 *   tok & 192 ==192 RUN     (tok & 63) repeats after one immediate store
 *   tok == 254      RGB     3 bytes r,g,b follow
 *   tok == 255      RGBA    4 bytes r,g,b,a follow
 *   tok & 192 == 64 LUMA    r -2+dr, g -2+dg, b -2+db (2 bits each)
 *   tok & 192 ==128 DINDEX  r -8+d+(b2>>4), b -8+d+(b2&15), g +d-32
 *
 * Every fetched sample (including INDEX results and the RUN token's own
 * store) is re-inserted into the 64-entry palette via the hash
 * (r*3 + g*5 + b*7 + a*11) & 63.
 *
 * The store layer is factored into the exportable helper
 * qoi_store_native_run(dst, packed, count, code) where `packed` carries
 * r|g<<8|b<<16|a<<24 (walk packs r at the low byte) and `code` selects the
 * target pixel layout:
 *
 *   0 : RGB565      (16-bit, no alpha)
 *   1 : RGB565 + straight alpha plane (handled inline by the walk)
 *   2 : RGB888      (b,g,r byte order — inline by the walk)
 *   3 : RGBA8888    (b,g,r,a byte order — keeps the packed alpha)
 *   4 : RGBX8888    (b,g,r,255 byte order — alpha forced opaque)
 *
 * The decode_area driver keeps a 24-byte stack walk context and, for
 * resumable region decodes, a caller-supplied 269-byte block: 13 bytes of
 * state (u16 row, u32 src_pos, u8 run_left, [r g b a] colour bytes at +9,
 * read/written as one unaligned word) plus the 256-byte palette image,
 * which is mutated in place (never copied back).
 */

#include "gsp_codec_priv.h"

/* ------------------------------------------------------------------ */
/* Walk context — exact field layout mirrors the prebuilt stack frame. */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *src;        /* @0  — stream base                    */
    uint32_t       limit;      /* @4  — src_len - 8 tail guard         */
    uint32_t       src_pos;    /* @8  — live byte offset               */
    uint32_t       run_left;   /* @12 — samples left in current run    */
    uint8_t        r;          /* @16 */ /* colour state (sb write-back) */
    uint8_t        g;          /* @17 */
    uint8_t        b;          /* @18 */
    uint8_t        a;          /* @19 */
    uint8_t       *palette;    /* @20 — external 256-byte palette block */
} qoi_walk_t;                  /* 24 bytes */

/* Resume block: 13-byte header at +0..+12 (colour word overlaps +9..+12
 * and is moved as one unaligned word, exactly like the prebuilt code)
 * followed by the 256-byte palette image at +13..+268. */
#define QOI_RESUME_ROW       0u   /* u16 */
#define QOI_RESUME_SRC_POS   4u   /* u32 */
#define QOI_RESUME_RUN_LEFT  8u   /* u8  */
#define QOI_RESUME_COLOUR    9u   /* u32 (unaligned: r,g,b,a) */
#define QOI_RESUME_PALETTE   13u  /* 256 bytes */

/* ------------------------------------------------------------------ */
/* 565 packing (the prebuilt magic chain: (v*249+1014)>>10<<11 etc.).   */
/* ------------------------------------------------------------------ */

static inline uint32_t rgb565(uint32_t r, uint32_t g, uint32_t b)
{
    return (((r * 249u + 1014u) >> 10) << 11) |
           (((g * 253u + 505u) >> 10) << 5) |
            ((b * 249u + 1014u) >> 11);
}

/* ------------------------------------------------------------------ */
/* qoi_check_header — "qoif" sanity, w/h match, channel/colour gates.   */
/* ------------------------------------------------------------------ */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

__attribute__((noinline))
static int qoi_check_header(const gsp_image_t *img)
{
    const uint8_t *buf;

    if (img == NULL || img->buf == NULL) {
        return -1;
    }
    if (img->len <= 20) {
        return -2;
    }
    buf = img->buf;
    if (*(const uint32_t *)buf != 0x66696f71u) {  /* "qoif" LE read */
        return -3;
    }
    if (img->w == 0 || img->h == 0) {
        return -6;
    }
    if (img->w != be32(buf + 4) || img->h != be32(buf + 8)) {
        return -6;
    }
    if ((uint32_t)(uint8_t)(buf[12] - 3u) > 1u) { /* channels: 3 or 4 */
        return -6;
    }
    return (buf[13] > 1u) ? -6 : 0;               /* colourspace 0/1 */
}

/* ------------------------------------------------------------------ */
/* validate_destination — surface descriptor sanity per pixel format.   */
/* ------------------------------------------------------------------ */

__attribute__((noinline))
static int validate_destination(const gsp_image_t *img,
                                const gsp_surface_t *dst)
{
    uint32_t fmt = dst->fmt;
    uint32_t bpp;
    uint32_t w = dst->w;
    uint32_t h = dst->h;
    uint64_t need;

    if (fmt <= 3u) {
        if (fmt == 0) {
            bpp = 2;
        } else if (fmt == 1) {
            bpp = 3;
        } else {
            if (fmt == 2 && img->sub != 1) {
                return -13;
            }
            bpp = 4;
        }
    } else if (fmt != 7) {
        return -13;
    } else {
        bpp = 2;
    }

    if (h == 0) {
        return -1;
    }

    need = (uint64_t)(h - 1u) * dst->stride + (uint64_t)w * bpp;

    if (fmt != 7) {
        if (w == 0) {
            return -1;
        }
        if (dst->stride < w * bpp) {
            return -1;
        }
        if (dst->base_px != 0) {
            return -1;
        }
        if ((need >> 32) != 0) {
            return -1;
        }
        if (dst->size < (uint32_t)need) {
            return -1;
        }
        return 0;
    }

    /* fmt 7: planar tail — dst->src carries the plane span as a value. */
    {
        uint32_t span = (dst->src != NULL)
                            ? (uint32_t)(uintptr_t)dst->src
                            : w;
        uint64_t rows = (uint64_t)(h - 1u) * span + w;

        if (w == 0) {
            return -1;
        }
        if (dst->stride < w * bpp) {
            return -1;
        }
        if (span < w) {
            return -1;
        }
        if ((need >> 32) != 0) {
            return -1;
        }
        if (dst->base_px < w * bpp) {
            return -1;
        }
        need = (uint64_t)dst->base_px + rows;
        if ((need >> 32) != 0) {
            return -1;
        }
        if (dst->size < (uint32_t)need) {
            return -1;
        }
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* qoi_store_native_run — hand-off store (export name matches ref).     */
/* Returns the (possibly advanced) destination pointer.                 */
/* ------------------------------------------------------------------ */

__attribute__((noinline))
uint8_t *qoi_store_native_run(uint8_t *dst, uint32_t packed, uint32_t count,
                              uint32_t code)
{
    uint32_t b = (packed >> 16) & 0xffu;
    uint32_t g = (packed >> 8) & 0xffu;
    uint32_t r =  packed        & 0xffu;
    uint8_t *start = dst;

    if (code == 0) {
        uint32_t v   = rgb565(r, g, b);
        uint8_t  lo  = (uint8_t)v;
        uint8_t  hi  = (uint8_t)(v >> 8);

        if (count == 1) {
            *(uint16_t *)dst = (uint16_t)v;
            return start;
        }
        if (lo == hi) {
            return memset(dst, lo, (size_t)count * 2u);
        }
        if (((uintptr_t)dst & 1u) != 0) {
            uint8_t *end = dst + (size_t)count * 2u;
            while (dst != end) {
                dst[0] = lo;
                dst[1] = hi;
                dst += 2;
            }
            return start;
        }
        if (((uintptr_t)dst & 2u) != 0) {
            *(uint16_t *)dst = (uint16_t)v;
            dst += 2;
            count -= 1;
            if (count == 1) {
                *(uint16_t *)dst = (uint16_t)v;
                return start;
            }
        }
        {
            uint32_t wide = ((uint32_t)v << 16) | v;
            while (count >= 2u) {
                *(uint32_t *)dst = wide;
                dst += 4;
                count -= 2;
            }
            if ((count & 1u) != 0) {
                *(uint16_t *)dst = (uint16_t)v;
            }
            return start;
        }
    }

    {
        uint32_t val;

        if (code == 3) {
            val = b | (g << 8) | (r << 16) | ((packed >> 24) << 24);
        } else {
            val = b | (g << 8) | (r << 16) | (0xffu << 24);
        }

        if (((uintptr_t)dst & 3u) != 0) {
            uint8_t *end = dst + (size_t)count * 4u;
            while (dst != end) {
                dst[0] = (uint8_t)val;
                dst[1] = (uint8_t)(val >> 8);
                dst[2] = (uint8_t)(val >> 16);
                dst[3] = (uint8_t)(val >> 24);
                dst += 4;
            }
        } else {
            uint8_t *end = dst + (size_t)count * 4u;
            while (dst != end) {
                *(uint32_t *)dst = val;
                dst += 4;
            }
        }
        return dst;
    }
}

/* ------------------------------------------------------------------ */
/* qoi_walk — resumable token state machine.                            */
/* ------------------------------------------------------------------ */

__attribute__((noinline, noipa))
static int qoi_walk(qoi_walk_t *ctx, uint32_t count, uint8_t *dst,
                    uint8_t *alpha, uint32_t kind, uint32_t bpp)
{
    const uint8_t *src      = ctx->src;
    uint32_t       limit    = ctx->limit;
    uint32_t       sp       = ctx->src_pos;
    uint32_t       run_left = ctx->run_left;
    uint32_t       r = ctx->r, g = ctx->g, b = ctx->b, a = ctx->a;
    uint8_t       *palette  = ctx->palette;
    uint8_t       *cursor   = dst;
    int            rc       = 0;

    if (count == 0) {
        goto write_back;
    }

    for (;;) {
        /* ---- run continuation (no fetch) --------------------------- */
        while (run_left != 0) {
            uint32_t take = (run_left < count) ? run_left : count;
            uint32_t n;

            run_left -= take;
            count    -= take;

            if (dst != NULL) {
                if (kind == 2) {
                    uint8_t *p = cursor;
                    uint8_t *e = cursor + take * 3u;
                    while (p != e) {
                        p[0] = (uint8_t)b;
                        p[1] = (uint8_t)g;
                        p[2] = (uint8_t)r;
                        p += 3;
                    }
                } else if (kind == 1) {
                    uint32_t v  = rgb565(r, g, b);
                    uint8_t  lo = (uint8_t)v;
                    uint8_t  hi = (uint8_t)(v >> 8);
                    uint8_t *p = cursor;
                    uint8_t *e = cursor + take * 2u;
                    while (p != e) {
                        p[0] = lo;
                        p[1] = hi;
                        p += 2;
                    }
                    memset(alpha, (uint8_t)a, take);
                } else {
                    uint32_t packed = r | (g << 8) | (b << 16) | (a << 24);
                    (void)qoi_store_native_run(cursor, packed, take, kind);
                }
                cursor += (size_t)take * bpp;
                if (count == 0) {
                    goto write_back;
                }
                if (alpha != NULL) {
                    alpha += take;
                }
                if (run_left == 0) {
                    break;      /* back to fetch */
                }
            } else {
                if (count == 0) {
                    goto write_back;
                }
                if (run_left == 0) {
                    break;      /* back to fetch */
                }
            }
        }

        /* ---- fetch one token --------------------------------------- */
        if (sp >= limit) {
            rc = -2;
            run_left = 0;
            goto write_back;
        }
        {
            uint8_t  tok = src[sp];
            uint32_t sp1 = sp + 1;

            if (tok == 254) {
                if (limit - sp1 < 2u) {
                    sp = sp1;
                    rc = -2;
                    run_left = 0;
                    goto write_back;
                }
                r = src[sp + 1];
                g = src[sp + 2];
                b = src[sp + 3];
                sp = sp + 4;
            } else if (tok == 255) {
                if (limit - sp1 < 3u) {
                    sp = sp1;
                    rc = -2;
                    run_left = 0;
                    goto write_back;
                }
                r = src[sp + 1];
                g = src[sp + 2];
                b = src[sp + 3];
                a = src[sp + 4];
                sp = sp + 5;
            } else if (tok > 63u) {
                uint32_t cls = tok & 192u;

                if (cls == 64u) {                       /* LUMA */
                    uint32_t dr = (tok >> 4) & 3u;
                    uint32_t db = (tok >> 2) & 3u;
                    uint32_t dg =  tok       & 3u;
                    r = (r - 2u + dr) & 0xffu;
                    g = (g - 2u + dg) & 0xffu;
                    b = (b - 2u + db) & 0xffu;
                    sp = sp1;
                } else if (cls == 128u) {               /* DINDEX */
                    uint8_t  b2;
                    uint32_t d;
                    if (sp1 >= limit) {
                        sp = sp1;
                        rc = -2;
                        run_left = 0;
                        goto write_back;
                    }
                    b2 = src[sp1];
                    d  = (tok & 63u) - 32u;
                    r = (r - 8u + d + (b2 >> 4)) & 0xffu;
                    b = (b - 8u + d + (b2 & 15u)) & 0xffu;
                    g = (g + d - 32u) & 0xffu;
                    sp = sp + 2;
                } else {                                /* RUN */
                    run_left = tok & 63u;
                    sp = sp1;
                }
            } else {                                    /* INDEX */
                const uint8_t *p = palette + (uint32_t)tok * 4u;
                r = p[0];
                g = p[1];
                b = p[2];
                a = p[3];
                sp = sp1;
            }

            /* ---- single sample ready: hash + palette re-insert ----- */
            {
                uint8_t *e = palette +
                    (((r * 3u) + (g * 5u) + (b * 7u) + (a * 11u)) & 63u) * 4u;
                e[0] = (uint8_t)r;
                e[1] = (uint8_t)g;
                e[2] = (uint8_t)b;
                e[3] = (uint8_t)a;
            }

            count -= 1;
            if (dst == NULL) {
                if (count == 0) {
                    goto write_back;
                }
                if (run_left == 0) {
                    continue;   /* fetch next */
                }
                continue;       /* run continuation loop above */
            }

            /* single-sample store, per kind */
            if (kind == 2) {
                cursor[0] = (uint8_t)b;
                cursor[1] = (uint8_t)g;
                cursor[2] = (uint8_t)r;
            } else if ((uint32_t)(kind - 3u) > 1u) {
                /* kinds 0 / 1 / >=5: RGB565 */
                *(uint16_t *)cursor = (uint16_t)rgb565(r, g, b);
                if (kind == 1 && alpha != NULL) {
                    *alpha = (uint8_t)a;
                }
            } else {
                /* kinds 3 / 4: RGBA8888 / RGBX8888 */
                cursor[0] = (uint8_t)b;
                cursor[1] = (uint8_t)g;
                cursor[2] = (uint8_t)r;
                cursor[3] = (kind == 3) ? (uint8_t)a : 0xffu;
            }
            cursor += bpp;

            if (count == 0) {
                goto write_back;
            }
            if (alpha != NULL) {
                alpha += 1;
            }
            if (run_left == 0) {
                continue;       /* fetch next */
            }
            /* run continuation loop above stores the rest */
        }
    }

write_back:
    ctx->r = (uint8_t)r;
    ctx->g = (uint8_t)g;
    ctx->b = (uint8_t)b;
    ctx->a = (uint8_t)a;
    ctx->run_left = run_left;
    ctx->src_pos  = sp;
    return rc;
}

/* ------------------------------------------------------------------ */
/* .srodata.end_marker.0 — 8-byte QOI terminator, kept as a dead data   */
/* section (the prebuilt compares it fully inlined; the section itself  */
/* carries no relocations).                                             */
/* ------------------------------------------------------------------ */

static const uint8_t end_marker[8] __attribute__((used)) =
    {0, 0, 0, 0, 0, 0, 0, 1};

/* ------------------------------------------------------------------ */
/* gsp_codec_qoi_solid_rgb565 — constant-colour fast path.              */
/* ------------------------------------------------------------------ */

int gsp_codec_qoi_solid_rgb565(const gsp_image_t *img, uint16_t *out)
{
    const uint8_t *buf;
    uint32_t n, pl, v, rem, fill_end;
    const uint8_t *p;

    if (img == NULL || out == NULL) {
        return 0;
    }
    if (img->codec != 5 || img->fmt != 0 || img->sub != 0 ||
        (img->stream & 1u) != 0) {
        return 0;
    }
    n = (uint32_t)img->w * img->h;
    if (n < 2u) {
        return 0;
    }
    pl = ((n + 60u) / 2u) / 31u;
    if (img->len != pl + 26u) {
        return 0;
    }
    if (qoi_check_header(img) != 0) {
        return 0;
    }
    buf = img->buf;
    if (buf[14] != 254u) {          /* the RGB token */
        return 0;
    }
    {
        const uint8_t *tail = buf + 18u + pl;
        if (*(const uint32_t *)tail != 0u ||
            *(const uint32_t *)(tail + 4) != 0x01000000u) {
            return 0;
        }
    }
    /* the filler run: buf[18 .. 18+pl-1) are all 0xFD (skipped when pl==1) */
    p = buf + 18u;
    fill_end = pl - 1u;
    if (fill_end != 0u) {
        const uint8_t *end = p + fill_end;
        do {
            if (*p != 253u) {
                return 0;
            }
            p++;
        } while (p != end);
    }
    v   = ((n - 2u) >> 1) / 31u;
    rem = (n - 2u) - v * 62u;
    if (buf[17u + pl] != (uint8_t)((rem | 192u) & 0xffu)) {
        return 0;
    }
    *out = (uint16_t)rgb565(buf[15], buf[16], buf[17]);
    return 1;
}

/* ------------------------------------------------------------------ */
/* gsp_codec_qoi_validate — token walk that consumes the whole stream.  */
/* ------------------------------------------------------------------ */

int gsp_codec_qoi_validate(const gsp_image_t *img)
{
    const uint8_t *src;
    uint32_t sp, limit, remaining;
    int rc = qoi_check_header(img);

    if (rc != 0) {
        return rc;
    }
    remaining = (uint32_t)img->w * img->h;
    if (remaining == 0) {
        return 0;
    }
    src   = img->buf;
    limit = img->len - 8u;
    sp    = 14;

    while (remaining != 0) {
        uint8_t  tok;
        uint32_t sp1;

        if (sp >= limit) {
            return -2;
        }
        tok = src[sp];
        sp1 = sp + 1;
        if ((int8_t)tok >= 0) {
            /* short token: one sample */
            remaining -= 1;
            sp = sp1;
            continue;
        }
        if (tok > 253u) {
            /* RGB (254) / RGBA (255): n = 3 + (tok & 1) payload bytes */
            uint32_t n = (tok & 1u) + 3u;
            if (limit - sp1 < n) {
                return -2;
            }
            sp = sp1 + n;
            remaining -= 1;
        } else if (tok > 191u) {
            /* RUN: (tok & 63) + 1 repeats — undershoot consumes all and
             * falls out of the loop with remaining == 0 */
            uint32_t run = (tok & 63u) + 1u;
            uint32_t take = remaining;
            if (take > run) {
                take = run;
            }
            remaining -= take;
            sp = sp1;
        } else {
            /* LUMA / DINDEX: two-byte token */
            if (sp1 >= limit) {
                return -2;
            }
            remaining -= 1;
            sp = sp + 2;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* qoi_decode_area — per-region driver with resumable state.            */
/* ------------------------------------------------------------------ */

__attribute__((noinline))
static int qoi_decode_area(const gsp_image_t *img, uint16_t x, uint16_t y,
                           const gsp_surface_t *dst, void *resume_v)
{
    uint8_t       *resume = (uint8_t *)resume_v;
    qoi_walk_t     ctx;
    uint8_t        pal[256];
    uint8_t       *palette;
    uint32_t       bpp, kind;
    uint32_t       margin, skip, span;
    uint32_t       row = 0;
    uint32_t       alpha_off = 0;
    uint8_t       *cursor;
    int            rc = 0;
    int            ok;

    if (dst->w == 0 || dst->h == 0 || img->w == 0 || img->h == 0 ||
        (int32_t)img->w < (int32_t)((uint32_t)x + dst->w) ||
        (int32_t)img->h < (int32_t)((uint32_t)y + dst->h)) {
        esp_log(1, "gsp_codec_qoi",
                "E (%lu) %s: QOI region mismatch: stream=%ux%u area=%ux%u\n",
                (unsigned long)esp_log_timestamp(), "gsp_codec_qoi",
                img->w, img->h, dst->w, dst->h);
        return -6;
    }

    /* format dispatch: bpp + store kind (if/else chain, like the prebuilt) */
    {
        uint32_t fmt = dst->fmt;

        if (fmt == 3) {
            bpp = 4; kind = 4;
        } else if (fmt > 3u) {
            if (fmt == 7) {
                bpp = 2; kind = 1;
            } else {
                bpp = (fmt < 6u) ? 1u : 0u; kind = 0;
            }
        } else if (fmt == 2) {
            bpp = 4; kind = 3;
        } else if (fmt == 1) {
            bpp = 3; kind = 2;
        } else {
            bpp = 2; kind = 0;
        }
    }

    if (resume != NULL) {
        row = *(const uint16_t *)(resume + QOI_RESUME_ROW);
        palette = resume + QOI_RESUME_PALETTE;
        if (row != 0) {
            uint32_t colour;
            uint32_t src_pos;

            if ((uint32_t)y < row) {
                return -1;
            }
            src_pos = *(const uint32_t *)(resume + QOI_RESUME_SRC_POS);
            if (src_pos < 14u || src_pos > img->len - 8u) {
                return -1;
            }
            colour = *(const uint32_t *)(resume + QOI_RESUME_COLOUR);
            ctx.src      = img->buf;
            ctx.limit    = img->len - 8u;
            ctx.src_pos  = src_pos;
            ctx.run_left = resume[QOI_RESUME_RUN_LEFT];
            ctx.r = (uint8_t)colour;
            ctx.g = (uint8_t)(colour >> 8);
            ctx.b = (uint8_t)(colour >> 16);
            ctx.a = (uint8_t)(colour >> 24);
            ctx.palette = palette;
        }
    }
    if (row == 0) {
        palette = (resume != NULL) ? resume + QOI_RESUME_PALETTE : pal;
        memset(palette, 0, 256);
        ctx.src      = img->buf;
        ctx.limit    = img->len - 8u;
        ctx.src_pos  = 14;
        ctx.run_left = 0;
        ctx.r = 0;
        ctx.g = 0;
        ctx.b = 0;
        ctx.a = 255;
        ctx.palette = palette;
    }

    span   = (dst->src != NULL) ? (uint32_t)(uintptr_t)dst->src
                                : (uint32_t)dst->w;
    margin = img->w - ((uint32_t)x + dst->w);
    skip   = (uint32_t)(y - row) * img->w + x;
    cursor = dst->buf;

    ok = 1;
    {
        uint32_t i;

        for (i = 0; i < dst->h; i++) {
            uint8_t *alpha_row = NULL;

            if (kind == 1) {
                /* alpha plane is absolute (dst->buf + base_px + row*span);
                 * cursor-relative math overflows the buffer by
                 * (h-1)*(stride) bytes (esp-emu benchmark crash root). */
                alpha_row = dst->buf + dst->base_px + alpha_off;
            }
            if (qoi_walk(&ctx, skip, NULL, NULL, kind, bpp) != 0) {
                return -2;
            }
            rc = qoi_walk(&ctx, dst->w, cursor, alpha_row, kind, bpp);
            alpha_off += span;
            cursor += dst->stride;
            skip = img->w - dst->w;
            if (rc != 0) {
                ok = 0;
                break;
            }
        }
    }

    if (ok && margin != 0) {
        rc = qoi_walk(&ctx, margin, NULL, NULL, kind, bpp);
        if (rc != 0) {
            ok = 0;
        }
    }
    if (ok && resume != NULL) {
        *(uint16_t *)(resume + QOI_RESUME_ROW) = (uint16_t)(y + dst->h);
        *(uint32_t *)(resume + QOI_RESUME_SRC_POS) = ctx.src_pos;
        resume[QOI_RESUME_RUN_LEFT] = (uint8_t)ctx.run_left;
        *(uint32_t *)(resume + QOI_RESUME_COLOUR) =
            (uint32_t)ctx.r | ((uint32_t)ctx.g << 8) |
            ((uint32_t)ctx.b << 16) | ((uint32_t)ctx.a << 24);
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* Public decode wrappers — validate, then tail into the area driver.   */
/* ------------------------------------------------------------------ */

int gsp_codec_qoi_decode(const gsp_image_t *img, const gsp_surface_t *dst)
{
    int rc;

    if (img->w != dst->w || img->h != dst->h) {
        return -1;
    }
    rc = validate_destination(img, dst);
    if (rc != 0) {
        return rc;
    }
    rc = qoi_check_header(img);
    if (rc != 0) {
        return rc;
    }
    return qoi_decode_area(img, 0, 0, dst, NULL);
}

int gsp_codec_qoi_decode_region(const gsp_image_t *img,
                                const gsp_region_rect_t *rect,
                                const gsp_surface_t *dst, void *resume)
{
    int rc;

    if (rect == NULL || dst->w != rect->w || dst->h != rect->h) {
        return -1;
    }
    rc = validate_destination(img, dst);
    if (rc != 0) {
        return rc;
    }
    rc = qoi_check_header(img);
    if (rc != 0) {
        return rc;
    }
    return qoi_decode_area(img, rect->x, rect->y, dst, resume);
}
