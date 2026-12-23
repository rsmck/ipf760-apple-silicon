#include "garo.h"

#include <stdlib.h>
#include <string.h>

#define ESC "\x1b"

/* Printer addressing grid used by ESC*p (HRESOLUTION/VRESOLUTION for model 0). */
#define GARO_DEVICE_DPI 1200

void garo_init(garo_t *g, const garo_job_t *job, buf_t *out)
{
    memset(g, 0, sizeof *g);
    g->job = *job;
    g->out = out;
}

void garo_free(garo_t *g)
{
    buf_free(&g->plane);
    buf_free(&g->packed);
    for (int c = 0; c < 3; c++)
        free(g->seed[c]);
}

static void pjl_int(buf_t *b, const char *name, long v)
{
    buf_printf(b, "@PJL SET %s=%ld\n", name, v);
}

static void pjl_str(buf_t *b, const char *name, const char *v)
{
    buf_printf(b, "@PJL SET %s=%s\n", name, v);
}

/* Section 1 "Job start" and section 2 (PJL variables, model 0 subset). */
void garo_begin_job(garo_t *g)
{
    const garo_job_t *j = &g->job;
    buf_t *b = g->out;

    buf_printf(b, ESC "%%-12345X");
    buf_printf(b, "@PJL\n@PJL RESET\n");
    pjl_int(b, "HRESOLUTION", GARO_DEVICE_DPI);
    pjl_int(b, "VRESOLUTION", GARO_DEVICE_DPI);
    if (j->qshift >= 0)
        pjl_str(b, "QSHIFT", j->qshift ? "1" : "0");
    pjl_str(b, "PAPER", j->paper_name);
    if (strstr(j->paper_name, "CUSTOM")) {
        pjl_int(b, "PAPERLENGTH", j->paper_length > 2032 ? j->paper_length : 2032);
        pjl_int(b, "PAPERWIDTH", j->paper_width > 2032 ? j->paper_width : 2032);
    } else {
        pjl_str(b, "PAPERORIENT", j->orient == 2 ? "LONGEDGE" : "SHORTEDGE");
    }
    pjl_int(b, "TOPMARGIN", j->margin_top);
    pjl_int(b, "BOTTOMMARGIN", j->margin_bottom);
    pjl_int(b, "LEFTMARGIN", j->margin_left);
    pjl_int(b, "RIGHTMARGIN", j->margin_right);
    pjl_str(b, "BANNER", j->banner ? "ON" : "OFF");
    pjl_str(b, "SAVE_PAPER", j->save_paper ? "ON" : "OFF");
    pjl_int(b, j->roll ? "ROLLMEDIA_CENTER" : "CUTMEDIA_CENTER", j->centered);

    buf_printf(b, ESC "%%0A");
    if (j->general_blocks)
        buf_append(b, j->general_blocks, j->general_len);
    buf_printf(b, ESC "E");
}

/* J5XX_ImageBand2 state reset: method, last x range and the seed rows (spec-pixelpath.md section 4). */
static void band_reset(garo_t *g)
{
    g->method = 0;
    g->lx0 = g->lx1 = 0;
    memset(g->seed_len, 0, sizeof g->seed_len);
}

/* Section 1 "Page start" plus BeginImage: 3 channels, 8 bits each, no text mask. */
void garo_begin_page(garo_t *g)
{
    /* SRL_ConfImageDat (GARO_Command @1cf0), no text mask: 3 or 1 channel(s) of 8 bits */
    static const uint8_t conf_rgb[6] = { 0x02, 0x03, 0x00, 8, 8, 8 };
    static const uint8_t conf_gray[10] = { 0x02, 0x01, 0, 0, 0, 0, 8, 0, 0, 0 };
    buf_t *b = g->out;

    buf_printf(b, ESC "&a1N");
    buf_printf(b, ESC "*p0x0Y");
    buf_printf(b, ESC "*t%dR", g->job.raster_dpi);
    if (g->job.channels == 1) {
        buf_printf(b, ESC "*v10W");
        buf_append(b, conf_gray, sizeof conf_gray);
    } else {
        buf_printf(b, ESC "*v6W");
        buf_append(b, conf_rgb, sizeof conf_rgb);
    }
    buf_printf(b, ESC "*r1A");
    /* last_y/last_x are statics of J5XX_ImageBand2 and survive page ends (spec-pixelpath.md section 4). */
    band_reset(g);
}

/*
 * Canon's lfppackbits2 (GARO_Command @c370): PackBits with its own rules for runs of 1 and 2, applied
 * to independent 127-byte input chunks (packbits_uint32). Reference: tools/re/garo_ref.py.
 */
static size_t lfppackbits2(const uint8_t *src, size_t n, uint8_t *out)
{
    size_t o = 0, p = 0, hdr = 0;
    int lit = 0;
    while (n > 0) {
        uint8_t c = src[p];
        size_t run = 1;
        while (run < n && src[p + run] == c)
            run++;
        p += run;
        n -= run;
        if (lit && run == 1) {
            uint8_t old = out[hdr];
            out[hdr] = (uint8_t)(old + 1);
            out[o++] = c;
            if (old == 0x7E)
                lit = 0;
        } else if (lit && run == 2) {
            if (((out[hdr] + 1) & 0xFF) + 2 > 0x7F) {   /* cannot extend: new literal holding the pair */
                hdr = o;
                out[o++] = 1;
                out[o++] = c;
                out[o++] = c;
            } else {
                out[hdr] = (uint8_t)(out[hdr] + 2);
                out[o++] = c;
                out[o++] = c;
            }
        } else {
            lit = 0;
            /* Runs are at most 127 here (chunked input), so the >= 0x81 split of the original never applies. */
            if (run < 2) {
                hdr = o;
                out[o++] = 0;
                out[o++] = c;
                lit = 1;
            } else {
                out[o++] = (uint8_t)(1 - run);
                out[o++] = c;
            }
        }
    }
    return o;
}

size_t garo_packbits(const uint8_t *src, size_t n, uint8_t *dst)
{
    size_t o = 0;
    while (n >= 0x80) {
        o += lfppackbits2(src, 0x7F, dst + o);
        src += 0x7F;
        n -= 0x7F;
    }
    return o + lfppackbits2(src, n, dst + o);
}

/*
 * Canon's SeedRow2 (GARO_Command @1730): PCL mode 3 delta of `cur` against the seed row of equal length.
 * Returns 0 bytes when the rows are equal. `out` needs 2 * n + 64 bytes. Reference: tools/re/garo_ref.py.
 */
size_t garo_seedrow2(const uint8_t *s, const uint8_t *cur, size_t n, uint8_t *out)
{
    size_t last = n;                       /* index of the last differing byte + 1 */
    while (last > 0 && s[last - 1] == cur[last - 1])
        last--;
    size_t o = 0, i = 0;
    while (i < last) {                     /* the reference stops when s[i:] == cur[i:] */
        size_t ext = 0, hdr;
        if (cur[i] == s[i]) {
            unsigned lo = 1, limit = 0x1F, first = 0x1F;
            i++;
            for (;;) {
                unsigned k = 0;
                int reached = 0;
                while (i + k < n && cur[i + k] == s[i + k]) {
                    k++;
                    if (k + lo == limit) {
                        reached = 1;
                        break;
                    }
                }
                if (reached) {
                    out[o++] = (uint8_t)first;
                    ext++;
                    i += k;
                    limit = 0xFF;
                    lo = 0;
                    first = 0xFF;
                    continue;
                }
                i += k;
                out[o++] = (uint8_t)(lo + k);
                break;
            }
            hdr = o - 1 - ext;
        } else {
            out[o++] = 0;
            hdr = o - 1;
        }
        for (;;) {                         /* replacement bytes, at most 8 per command */
            int first_b = 1;
            while (i < n && cur[i] != s[i]) {
                if (!first_b)
                    out[hdr] = (uint8_t)(out[hdr] + 0x20);
                out[o++] = cur[i++];
                first_b = 0;
                if (i >= n || out[hdr] >= 0xE0)
                    break;
            }
            if (i < n && cur[i] != s[i] && out[hdr] >= 0xE0) {
                out[o++] = 0;
                hdr = o - 1;
                continue;
            }
            break;
        }
    }
    return o;
}

static void ensure_method(garo_t *g, int method)
{
    if (g->method != method) {
        buf_printf(g->out, ESC "*b%dM", method);
        g->method = method;
    }
}

static void emit_row(garo_t *g, int c, int nc, const uint8_t *d, size_t n)
{
    buf_printf(g->out, ESC "*b%zu%c", n, c < nc - 1 ? 'V' : 'W');
    buf_append(g->out, d, n);
}

/*
 * Band positioning and row transfer (spec-pixelpath.md section 4): the first row of a band that is not
 * seeded is PackBits (method 2), every other row is a mode 3 delta against the previous row of the plane.
 */
void garo_band(garo_t *g, const uint8_t *rows, size_t stride,
               uint32_t y0, uint32_t y1, uint32_t x0, uint32_t width)
{
    buf_t *b = g->out;
    uint32_t scale = GARO_DEVICE_DPI / (uint32_t)g->job.raster_dpi;
    int fresh;

    if (y0 < g->last_y) {
        g->last_y = g->last_x = 0;
        fresh = 1;
    } else if (g->last_y != 0 && x0 == 0 && g->last_x == 0) {
        fresh = 0;
        if (y0 != g->last_y) {
            buf_printf(b, ESC "*b%dY", (int)(int16_t)(uint16_t)(y0 - g->last_y));
            band_reset(g);
        }
    } else {
        fresh = 1;
    }
    if (fresh) {
        buf_printf(b, ESC "*p%ux%uY", scale * x0, scale * y0);
        buf_printf(b, ESC "*r1A");
        band_reset(g);
    }
    g->last_y = y1;
    g->last_x = x0;

    int changed = g->lx0 != x0 || g->lx1 != x0 + width;
    g->lx0 = x0;
    g->lx1 = x0 + width;
    int nc = g->job.channels == 1 ? 1 : 3;
    int seeded = !changed && (g->seed_len[0] || g->seed_len[1] || g->seed_len[2]);

    if (g->seed_cap < width) {
        for (int c = 0; c < 3; c++) {
            free(g->seed[c]);
            g->seed[c] = calloc(width, 1);
            if (!g->seed[c])
                abort();
        }
        g->seed_cap = width;
    }
    buf_reserve(&g->plane, 3 * (size_t)width);
    buf_reserve(&g->packed, 2 * (size_t)width + 64);
    uint8_t *cur[3] = { g->plane.data, g->plane.data + width, g->plane.data + 2 * (size_t)width };
    for (uint32_t r = 0; r < y1 - y0; r++) {
        const uint8_t *row = rows + (size_t)r * stride;
        for (int c = 0; c < nc; c++)       /* ChangeColorFormat_8BITSOUT: planar */
            for (uint32_t x = 0; x < width; x++)
                cur[c][x] = row[nc * x + c];
        if (g->job.uncompressed) {
            for (int c = 0; c < nc; c++)
                emit_row(g, c, nc, cur[c], width);
        } else if (!seeded && r == 0) {
            ensure_method(g, 2);
            for (int c = 0; c < nc; c++)
                emit_row(g, c, nc, g->packed.data, garo_packbits(cur[c], width, g->packed.data));
        } else {
            ensure_method(g, 3);
            for (int c = 0; c < nc; c++)
                emit_row(g, c, nc, g->packed.data, garo_seedrow2(g->seed[c], cur[c], width, g->packed.data));
        }
        for (int c = 0; c < nc; c++) {     /* the row just sent is the seed of the next one */
            memcpy(g->seed[c], cur[c], width);
            g->seed_len[c] = width;
        }
    }
}

void garo_end_page(garo_t *g)
{
    buf_printf(g->out, ESC "E");
}

void garo_end_job(garo_t *g)
{
    buf_printf(g->out, ESC "%%-12345X");
}
