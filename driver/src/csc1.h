/*
 * CSC1: Canon's 3D colour LUT applied to every non-white pixel (spec-pixelpath.md section 3),
 * 14-bit tetrahedral interpolation (hibic2 _hbc2c1_xform_3dlut_8_hq_8 @4a03), exact integer arithmetic.
 */
#ifndef IPF_CSC1_H
#define IPF_CSC1_H

#include <stddef.h>
#include <stdint.h>

#define CSC1_MAXN 16

typedef struct {
    int kind;                      /* 0 = 3D LUT; 'g' gray, 'b' black (bitmap), 't' through: fixed formulas */
    int channels;                  /* output bytes per pixel: 3, or 1 for 'g' and 'b' */
    int n;
    uint16_t axes[3][CSC1_MAXN];
    uint16_t *nodes;               /* n^3 x 3, 14 bit, node index (r*n+g)*n+b */
    uint8_t *idx[3];               /* cell index per 14-bit value */
    uint32_t rec[3][CSC1_MAXN];    /* 4194304 / cell size */
    uint8_t white[3];
    uint8_t last_in[3], last_out[3];
    int have_last;
} csc1_t;

/* Parse a cNNNN.bin file (see tools/gen_colour_data.py). Returns 0 on success. */
int csc1_load(csc1_t *t, const uint8_t *data, size_t len);
void csc1_free(csc1_t *t);
/* Convert npix RGB8 pixels to npix * t->channels bytes. */
void csc1_convert(csc1_t *t, const uint8_t *src, uint8_t *dst, size_t npix);
/* 16-bit instance (ColorModel RGB48): npix RGB16 pixels to npix RGB16 pixels, host byte order
 * (pick_rgb_16_hq @2ad9, xform_3dlut_16_hq_16 @56ef, put_rgb_res_hq_16 @2ff1 / put_through_16_16 @314a).
 * Only for kind 0 and 't'; returns -1 for the gray kinds. */
int csc1_convert16(const csc1_t *t, const uint16_t *src, uint16_t *dst, size_t npix);

#endif
