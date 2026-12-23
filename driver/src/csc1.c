#include "csc1.h"

#include <stdlib.h>
#include <string.h>

int csc1_load(csc1_t *t, const uint8_t *d, size_t len)
{
    memset(t, 0, sizeof *t);
    if (len < 1)
        return -1;
    t->channels = 3;
    if (len == 1 && (d[0] == 'g' || d[0] == 'b' || d[0] == 't')) {
        /* csc1gray / csc1blck / csc1thrh (hibic2 hbc2c1_set_instance @991): no LUT */
        t->kind = d[0];
        t->channels = d[0] == 't' ? 3 : 1;
        return 0;
    }
    int n = d[0];
    if (n < 3 || n > CSC1_MAXN)
        return -1;
    size_t nn = (size_t)n * n * n;
    if (len != 1 + 6 * (size_t)n + 6 * nn)
        return -1;
    t->n = n;
    const uint8_t *p = d + 1;
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < n; i++, p += 2)
            t->axes[a][i] = (uint16_t)(p[0] | p[1] << 8);
    t->nodes = malloc(nn * 3 * sizeof(uint16_t));
    if (!t->nodes)
        return -1;
    for (size_t k = 0; k < nn * 3; k++, p += 2)
        t->nodes[k] = (uint16_t)(p[0] | p[1] << 8);
    for (int a = 0; a < 3; a++) {
        t->idx[a] = malloc(0x4000);
        if (!t->idx[a]) {
            csc1_free(t);
            return -1;
        }
        int i = 0;
        for (int v = 0; v < 0x4000; v++) {    /* @2190: cell index, at most n-2 */
            if (i != n - 2 && v >= t->axes[a][i + 1])
                i++;
            t->idx[a][v] = (uint8_t)i;
        }
        for (i = 0; i < n - 1; i++) {         /* @298a */
            int step = t->axes[a][i + 1] - t->axes[a][i];
            if (step <= 0) {
                csc1_free(t);
                return -1;
            }
            t->rec[a][i] = 4194304u / (uint32_t)step;
        }
    }
    for (int c = 0; c < 3; c++)
        t->white[c] = (uint8_t)(t->nodes[(nn - 1) * 3 + c] >> 6);
    return 0;
}

void csc1_free(csc1_t *t)
{
    free(t->nodes);
    for (int a = 0; a < 3; a++)
        free(t->idx[a]);
    memset(t, 0, sizeof *t);
}

static inline uint32_t e14(unsigned x)
{
    return ((x << 6) | (x >> 2)) & 0xFFFF;
}

/* Axis order of the six tetrahedra (spec-pixelpath.md 3.4): 1 r,g,b  2 r,b,g  3 b,r,g  4 g,r,b  5 g,b,r  6 b,g,r. */
static const int WALK[7][3] = { { 0, 0, 0 }, { 0, 1, 2 }, { 0, 2, 1 }, { 2, 0, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 1, 0 } };

/* Tetrahedral interpolation of the 14-bit input v; m = the 14-bit (u16) results before the output shift. */
static void interp(const csc1_t *t, const uint32_t v[3], uint32_t m[3]);

static void px(const csc1_t *t, const uint8_t *in, uint8_t *out)
{
    uint32_t v[3] = { e14(in[0]), e14(in[1]), e14(in[2]) }, m[3];
    if (v[0] == 0x3FFF && v[1] == 0x3FFF && v[2] == 0x3FFF) {
        memcpy(out, t->white, 3);
        return;
    }
    interp(t, v, m);
    for (int c = 0; c < 3; c++)
        out[c] = (uint8_t)((m[c] >> 6) & 0xFF);
}

static inline uint16_t e16(uint32_t v)
{
    return (uint16_t)(((v << 2) | (v >> 12)) & 0xFFFF);
}

int csc1_convert16(const csc1_t *t, const uint16_t *src, uint16_t *dst, size_t npix)
{
    if (t->kind && t->kind != 't')
        return -1;
    size_t nn = (size_t)t->n * t->n * t->n;
    for (size_t k = 0; k < npix; k++, src += 3, dst += 3) {
        uint32_t v[3] = { src[0] >> 2u, src[1] >> 2u, src[2] >> 2u }, m[3];
        if (t->kind == 't' || (v[0] == 0x3FFF && v[1] == 0x3FFF && v[2] == 0x3FFF)) {
            for (int c = 0; c < 3; c++)
                m[c] = t->kind == 't' ? v[c] : t->nodes[(nn - 1) * 3 + c];
        } else
            interp(t, v, m);
        for (int c = 0; c < 3; c++)
            dst[c] = e16(m[c]);
    }
    return 0;
}

static void interp(const csc1_t *t, const uint32_t v[3], uint32_t m[3])
{
    int n = t->n;
    int i[3];
    uint32_t d[3], f[3];
    for (int c = 0; c < 3; c++) {
        i[c] = t->idx[c][v[c]];
        d[c] = (v[c] - t->axes[c][i[c]]) * t->rec[c][i[c]];
        f[c] = d[c] >> 12;
    }
    int rg;
    if (d[0] < d[1])
        rg = d[0] < d[2] ? (d[1] < d[2] ? 6 : 5) : 4;
    else
        rg = d[1] >= d[2] ? 1 : (d[0] >= d[2] ? 2 : 3);
    int o[4][3] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 1, 1, 1 } };
    o[1][WALK[rg][0]] = 1;
    o[2][WALK[rg][0]] = 1;
    o[2][WALK[rg][1]] = 1;
    const uint16_t *P[4];
    for (int k = 0; k < 4; k++)
        P[k] = t->nodes + 3 * (((size_t)(i[0] + o[k][0]) * n + (size_t)(i[1] + o[k][1])) * n + (size_t)(i[2] + o[k][2]));
    for (int c = 0; c < 3; c++) {
        int64_t s = 0;
        for (int k = 0; k < 3; k++)
            s += (int64_t)((int)P[k + 1][c] - (int)P[k][c]) * f[WALK[rg][k]];
        m[c] = (uint32_t)(((s >> 10) + P[0][c]) & 0xFFFF);
    }
}

void csc1_convert(csc1_t *t, const uint8_t *src, uint8_t *dst, size_t npix)
{
    if (t->kind == 't') {              /* put_through_16_8 of the 14-bit input: unchanged */
        memcpy(dst, src, 3 * npix);
        return;
    }
    if (t->kind == 'g') {              /* cal_gray_hq @4067 on 14-bit values, put_gray_res_16_8 (>> 6) */
        for (size_t k = 0; k < npix; k++, src += 3)
            dst[k] = (uint8_t)((((e14(src[0]) * 0x4CCDu + e14(src[1]) * 0x999Au + e14(src[2]) * 0x1999u) >> 16) & 0xFFFF) >> 6);
        return;
    }
    if (t->kind == 'b') {              /* cal_black_hq @42ba: white stays white, everything else is black */
        for (size_t k = 0; k < npix; k++, src += 3)
            dst[k] = src[0] == 0xFF && src[1] == 0xFF && src[2] == 0xFF ? 0xFF : 0;
        return;
    }
    for (size_t k = 0; k < npix; k++, src += 3, dst += 3) {
        if (t->have_last && !memcmp(src, t->last_in, 3)) {
            memcpy(dst, t->last_out, 3);
            continue;
        }
        px(t, src, dst);
        memcpy(t->last_in, src, 3);
        memcpy(t->last_out, dst, 3);
        t->have_last = 1;
    }
}
