#include "data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *data = NULL;
    long n;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0) {
        data = malloc(n ? (size_t)n : 1);
        if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
        *len = (size_t)n;
    }
    fclose(f);
    return data;
}

static unsigned le16(const uint8_t *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8;
}

int ipf_data_open(ipf_data_t *d, const char *datadir)
{
    char path[1100];
    size_t len = 0;
    memset(d, 0, sizeof *d);
    snprintf(d->dir, sizeof d->dir, "%s/tables", datadir);
    snprintf(path, sizeof path, "%s/index.bin", d->dir);
    uint8_t *b = read_all(path, &len);
    if (!b)
        return -1;
    int n = len >= 12 ? (int)le16(b + 6) : -1;
    int nv = len >= 12 ? (int)le16(b + 10) : -1;
    if (len < 12 || memcmp(b, "IPFT", 4) || le16(b + 4) != 3 || n < 0 || len < 12 + (size_t)n * 36 + (size_t)nv * 20) {
        free(b);
        return -1;
    }
    d->nrows = n;
    d->nvariants = nv;
    d->variants = calloc((size_t)nv ? (size_t)nv : 1, sizeof *d->variants);
    if (!d->variants) {
        free(b);
        return -1;
    }
    for (int i = 0; i < nv; i++) {
        const uint8_t *p = b + 12 + 36 * (size_t)n + 20 * (size_t)i;
        ipf_variant_t *v = &d->variants[i];
        v->medium = (uint16_t)le16(p);
        v->opt = p[2]; v->pm = p[3]; v->res = p[4]; v->mode = p[5]; v->kind = p[6];
        for (int k = 0; k < 6; k++)
            v->blk[k] = (uint16_t)le16(p + 8 + 2 * k);
    }
    d->jobgroup = (int)le16(b + 8);
    d->rows = calloc((size_t)n ? (size_t)n : 1, sizeof *d->rows);
    if (!d->rows) {
        free(b);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        const uint8_t *p = b + 12 + 36 * i;
        ipf_row_t *r = &d->rows[i];
        r->medium = (uint16_t)le16(p);
        r->opt = p[2];
        r->pm = p[3];
        r->res = p[4];
        r->outbits = p[5];
        r->compress = p[6];
        r->mode = p[7];
        r->cpca1 = (uint16_t)le16(p + 8);
        r->cpca2 = (uint16_t)le16(p + 10);
        r->hint = (uint16_t)le16(p + 12);
        r->csc1 = (uint16_t)le16(p + 14);
        for (int k = 0; k < 6; k++)
            r->blk[k] = (uint16_t)le16(p + 16 + 2 * k);
        r->csc1_sat = (uint16_t)le16(p + 28);
        r->csc1_col = (uint16_t)le16(p + 30);
        r->qshift = (uint16_t)le16(p + 32);
    }
    free(b);
    return 0;
}

void ipf_data_close(ipf_data_t *d)
{
    free(d->rows);
    free(d->variants);
    memset(d, 0, sizeof *d);
}

const ipf_row_t *ipf_data_find(const ipf_data_t *d, int medium, int opt, int pm, int res, int mode)
{
    for (int i = 0; i < d->nrows; i++) {
        const ipf_row_t *r = &d->rows[i];
        if (r->medium == medium && r->opt == opt && r->pm == pm && r->res == res && r->mode == mode)
            return r;
    }
    return NULL;
}

const ipf_variant_t *ipf_data_variant(const ipf_data_t *d, const ipf_row_t *row, int kind)
{
    for (int i = 0; i < d->nvariants; i++) {
        const ipf_variant_t *v = &d->variants[i];
        if (v->medium == row->medium && v->opt == row->opt && v->pm == row->pm && v->res == row->res &&
            v->mode == row->mode && v->kind == kind)
            return v;
    }
    return NULL;
}

uint8_t *ipf_data_file(const ipf_data_t *d, char kind, int id, size_t *len)
{
    char path[1200];
    snprintf(path, sizeof path, "%s/%c%04x.bin", d->dir, kind, id);
    return read_all(path, len);
}
