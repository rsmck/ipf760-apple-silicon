/*
 * GARO page description language encoder (Canon imagePROGRAF).
 *
 * GARO is a PJL header followed by HP-RTL style raster commands. This encoder
 * reproduces what Canon's GARO_Command.framework emits for the iPF760
 * (PrinterModelID 0, 3-channel 8-bit RGB, PackBits). Section numbers refer to
 * docs/re/spec-garo.md.
 */
#ifndef IPF_GARO_H
#define IPF_GARO_H

#include <stddef.h>
#include <stdint.h>

#include "buf.h"

typedef struct {
    /* Job (PJL) settings, lengths in 0.1 mm. */
    const char *paper_name;   /* @PJL SET PAPER, e.g. "ISO_A4" or "CUSTOM" */
    int orient;               /* 1 = SHORTEDGE, 2 = LONGEDGE (ignored for CUSTOM) */
    int paper_width, paper_length;
    int margin_left, margin_top, margin_right, margin_bottom;
    int roll;                 /* roll paper: ROLLMEDIA_CENTER, else CUTMEDIA_CENTER */
    int centered;             /* GARO_PrintCentered */
    int save_paper;           /* GARO_IsNotPrintSpace: SAVE_PAPER ON */
    int banner;               /* GARO_IsBanner: BANNER ON */
    int qshift;               /* @PJL SET QSHIFT value 0 / 1 before PAPER; -1 = not sent (J5XX_BeginJob @450f) */
    const uint8_t *general_blocks; /* raw ESC$b#W blocks captured from Canon, or NULL */
    size_t general_len;

    /* Raster settings. */
    int raster_dpi;           /* ESC*t#R, the raster resolution (150..1200) */
    int channels;             /* 3 (RGB) or 1 (gray: ColorMode 2, 4, 7); 0 means 3 */
    int uncompressed;         /* test mode: send rows raw (method 0) instead of PackBits */
} garo_job_t;

typedef struct {
    garo_job_t job;
    buf_t *out;
    int method;               /* compression method last announced with ESC*b#M, 0 = none */
    uint32_t last_y, last_x;  /* end row and start column of the previous band */
    uint32_t lx0, lx1;        /* x range of the previous band (seed validity) */
    uint8_t *seed[3];         /* previous row of each plane */
    uint32_t seed_len[3], seed_cap;
    buf_t plane, packed;      /* scratch buffers */
} garo_t;

void garo_init(garo_t *g, const garo_job_t *job, buf_t *out);
void garo_free(garo_t *g);

void garo_begin_job(garo_t *g);
void garo_begin_page(garo_t *g);

/*
 * Send one band of interleaved 8-bit rows (job.channels bytes per pixel). `rows` points at the first
 * pixel of column x0 of row y0; `stride` is the byte distance between rows.
 * Coordinates are raster pixels from the top-left of the printable area,
 * band covers rows [y0, y1) and columns [x0, x0 + width).
 */
void garo_band(garo_t *g, const uint8_t *rows, size_t stride,
               uint32_t y0, uint32_t y1, uint32_t x0, uint32_t width);

void garo_end_page(garo_t *g);
void garo_end_job(garo_t *g);

/* PackBits (TIFF/PCL mode 2) of n bytes in independent 127-byte chunks, as Canon. Exposed for tests. */
size_t garo_packbits(const uint8_t *src, size_t n, uint8_t *dst);

/* Canon SeedRow2: PCL mode 3 delta of cur against seed (both n bytes). out needs 2n+64 bytes. */
size_t garo_seedrow2(const uint8_t *seed, const uint8_t *cur, size_t n, uint8_t *out);

#endif
