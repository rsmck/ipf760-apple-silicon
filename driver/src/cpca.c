#include "cpca.h"

#include <iconv.h>
#include <string.h>

void cpca_init(cpca_t *c, FILE *out)
{
    memset(c, 0, sizeof *c);
    c->out = out;
    c->seq = 1;
}

void cpca_free(cpca_t *c)
{
    buf_free(&c->pending);
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    put_be16(p, (uint16_t)(v >> 16));
    put_be16(p + 2, (uint16_t)v);
}

static int write_header(cpca_t *c, uint8_t flags, uint16_t opcode, size_t param_len)
{
    uint8_t h[CPCA_HEADER_SIZE] = { 0xCD, 0xCA, 0x10, flags };
    put_be16(h + 4, opcode);
    put_be16(h + 6, c->seq);   /* Canon's driver sends 1 in every packet (spec-cpca.md section 1) */
    put_be16(h + 8, (uint16_t)param_len);
    /* bytes 10..19: user info (two zero BE32 words) and reserved, as Canon. */
    c->written += sizeof h;
    return fwrite(h, 1, sizeof h, c->out) == sizeof h ? 0 : -1;
}

int cpca_packet(cpca_t *c, uint8_t flags, uint16_t opcode, const uint8_t *param, size_t len)
{
    if (c->raw)
        return 0;
    if (len > 0xFFFF || write_header(c, flags, opcode, len) < 0)
        return -1;
    c->written += len;
    return len == 0 || fwrite(param, 1, len, c->out) == len ? 0 : -1;
}

int cpca_set_document_u8(cpca_t *c, uint16_t attr, uint8_t value)
{
    uint8_t p[3];
    put_be16(p, attr);
    p[2] = value;
    return cpca_packet(c, 0, CPCA_OP_SET_DOCUMENT, p, sizeof p);
}

int cpca_set_document_u16(cpca_t *c, uint16_t attr, uint16_t value)
{
    uint8_t p[4];
    put_be16(p, attr);
    put_be16(p + 2, value);
    return cpca_packet(c, 0, CPCA_OP_SET_DOCUMENT, p, sizeof p);
}

/* ---- parameter builders (all CPCA values are big-endian) ---- */

static void be16(buf_t *b, unsigned v)
{
    buf_byte(b, (uint8_t)(v >> 8));
    buf_byte(b, (uint8_t)v);
}

/*
 * UTF-8 title -> Shift-JIS (CNG encoding id 17), whole characters only, stops at the first character
 * that does not convert or does not fit in `limit` bytes (CFStringGetBytes with lossByte 0, spec-cpca.md
 * section 4). ASCII is copied as is.
 */
static size_t sjis(const char *s, size_t limit, uint8_t *out)
{
    size_t o = 0;
    iconv_t cd = (iconv_t)-1;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x80) {
            if (o + 1 > limit)
                break;
            out[o++] = c;
            s++;
            continue;
        }
        size_t n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 0;
        if (n == 0 || strnlen(s, n) < n)
            break;
        if (cd == (iconv_t)-1 && (cd = iconv_open("SHIFT_JIS", "UTF-8")) == (iconv_t)-1)
            break;
        char piece[8], *in = (char *)s, *op = piece;
        size_t il = n, ol = sizeof piece;
        if (iconv(cd, &in, &il, &op, &ol) == (size_t)-1 || il)
            break;
        size_t pl = sizeof piece - ol;
        if (o + pl > limit)
            break;
        memcpy(out + o, piece, pl);
        o += pl;
        s += n;
    }
    if (cd != (iconv_t)-1)
        iconv_close(cd);
    return o;
}

/* One JobStart2 element: BE16 id, BE16 length, data. */
static void elem(buf_t *b, unsigned id, const uint8_t *data, size_t len)
{
    be16(b, id);
    be16(b, (unsigned)len);
    buf_append(b, data, len);
}

static void elem_name(buf_t *b, unsigned id, const char *title, size_t limit)
{
    uint8_t v[2 + 1 + 255];
    size_t n = sjis(title, limit, v + 3);
    v[0] = 0;
    v[1] = 17;               /* encoding id: Shift-JIS */
    v[2] = (uint8_t)n;
    elem(b, id, v, 3 + n);
}

/* Time attribute 0x0009, UTC, seconds resolution (spec-cpca.md section 4). */
static void time_attr(uint8_t out[8], time_t when)
{
    struct tm tm;
    gmtime_r(&when, &tm);
    int year = tm.tm_year + 1900, wd = tm.tm_wday == 0 ? 7 : tm.tm_wday;
    out[0] = (uint8_t)(year >> 4);
    out[1] = (uint8_t)(((year & 15) << 4) | (tm.tm_mon + 1));
    out[2] = (uint8_t)((tm.tm_mday << 3) | wd);
    out[3] = 0;
    out[4] = (uint8_t)tm.tm_hour;
    out[5] = (uint8_t)tm.tm_min;
    put_be16(out + 6, (uint16_t)(tm.tm_sec * 1000));
}

/* Constant first 16 bytes of ClientJobID (libcanon_cpca vaddr 0x5E567). */
static const uint8_t CLIENT_JOB_ID_CONST[16] = { 0x8B, 0xF2, 0x3A, 0x27, 0x2E, 0x1E, 0x44, 0xD4,
                                                 0xB2, 0x1F, 0x57, 0x32, 0x97, 0xD7, 0x93, 0xAB };

static void pkt(buf_t *b, uint16_t op, const uint8_t *param, size_t len)
{
    uint8_t h[CPCA_HEADER_SIZE] = { 0xCD, 0xCA, 0x10, 0 };
    put_be16(h + 4, op);
    put_be16(h + 6, 1);
    put_be16(h + 8, (uint16_t)len);
    buf_append(b, h, sizeof h);
    buf_append(b, param, len);
}

static void pk_attr(buf_t *b, uint16_t op, unsigned attr, const uint8_t *val, size_t len)
{
    uint8_t p[300];
    put_be16(p, (uint16_t)attr);
    memcpy(p + 2, val, len);
    pkt(b, op, p, 2 + len);
}

static void pk_pdlenv(buf_t *b, unsigned attr, const uint8_t *val, size_t len)
{
    uint8_t p[16] = { 0, 0, 0, 0 };
    put_be16(p + 4, (uint16_t)attr);
    memcpy(p + 6, val, len);
    pkt(b, CPCA_OP_SET_PDLENV, p, 6 + len);
}

int cpca_prologue(cpca_t *c, const cpca_job_t *j)
{
    if (c->raw)
        return 0;
    const jobinfo_t *ji = j->ji;
    buf_t b = { 0 };
    buf_t js = { 0 };
    uint8_t v[80];

    /* JobStart2 (0x6B): attribute count, then the attributes of zJobStart2 @9a70 in order. */
    v[0] = 1;                                        /* ExecutionMode */
    elem(&js, 0x00F0, v, 1);
    v[0] = 3; v[1] = 0; v[2] = 0;                    /* ContainerObject: count 0 */
    elem(&js, 0x0130, v, 3);
    elem_name(&js, 0x0004, j->title, 0x20);          /* JobName */
    elem_name(&js, 0x0117, j->title, 0x80);          /* DetailName */
    v[0] = 0; v[1] = 4; v[2] = 0;                    /* Owner: encoding 4, empty */
    elem(&js, 0x0006, v, 3);
    uint8_t cj[64] = { 0 };
    memcpy(cj, CLIENT_JOB_ID_CONST, 16);
    char idstr[16];
    snprintf(idstr, sizeof idstr, "%u", j->jobid);
    memcpy(cj + 0x18, idstr, strnlen(idstr, 8));
    size_t hl = strnlen(j->host, 15);                /* gethostname(buf, 16): first 15 bytes */
    memcpy(cj + 0x20, j->host, hl);
    memcpy(cj + 0x30, j->host, hl);
    elem(&js, 0x0118, cj, sizeof cj);
    time_attr(v, j->when);
    elem(&js, 0x0009, v, 8);
    uint8_t jp[2 + 4096];
    put_be16(jp, 7);
    memcpy(jp + 2, js.data, js.len);
    pkt(&b, CPCA_OP_JOB_START2, jp, 2 + js.len);
    buf_free(&js);

    v[0] = 0x04; v[1] = 0x01; v[2] = 0xA7; v[3] = 0x68;   /* CreatorID 0x0401A768 (4011) */
    pk_pdlenv(&b, 0x4011, v, 4);
    put_be16(v, (uint16_t)j->jobgroup);                   /* JobGroupID (4018), from the media database */
    pk_pdlenv(&b, 0x4018, v, 2);

    static const uint8_t binder[4] = { 0x01, 0x2D, 0, 0 }, document[4] = { 0x01, 0x91, 0, 0 };
    pkt(&b, CPCA_OP_BINDER_START, binder, 4);
    put_be16(v, 1);
    pk_attr(&b, CPCA_OP_SET_BINDER, 0x07D7, v, 2);   /* BinderCopies */
    pkt(&b, CPCA_OP_DOCUMENT_START, document, 4);

    v[0] = 0x7B; v[1] = 0; v[2] = 0;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x002E, v, 3);                 /* Format */
    v[0] = (uint8_t)ji->nup;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x08B5, v, 1);                 /* Nup: GARO_CPCA_LayoutNUp */
    v[0] = 1; v[1] = (uint8_t)ji->cpca_tray; v[2] = 0; v[3] = 0;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x086E, v, 4);                 /* PriorityArray */
    v[0] = (uint8_t)ji->row->cpca1; v[1] = 0xFE;                     /* Medium: type, colour, size, W, H, orientation */
    put_be16(v + 2, (uint16_t)ji->medium_size);
    put_be32(v + 4, (uint32_t)ji->medium_width);
    put_be32(v + 8, (uint32_t)ji->medium_height);
    v[12] = (uint8_t)ji->medium_orient;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x07ED, v, 13);
    put_be16(v, 1);
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x07D7, v, 2);                 /* Copy */
    {
        uint8_t m[2 + 1 + 255];
        size_t n = sjis(j->title, 40, m + 3);                        /* PanelMessage, MaxLength 40 */
        m[0] = 0; m[1] = 17; m[2] = (uint8_t)n;
        pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x085C, m, 3 + n);
    }
    v[0] = 1; put_be16(v + 1, ji->row->cpca2);
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x08A6, v, 3);                 /* MediumEx */
    v[0] = (uint8_t)ji->cpca_print_method;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x07FA, v, 1);
    if (ji->cpca_cutting >= 0) {
        v[0] = (uint8_t)ji->cpca_cutting;
        pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x08A9, v, 1);
    }
    v[0] = (uint8_t)ji->cpca_quality_lv;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x0927, v, 1);
    v[0] = (uint8_t)ji->oneway;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x0933, v, 1);                 /* Oneway: 2 = unidirectional */
    v[0] = (uint8_t)ji->cpca_borderless;
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x0969, v, 1);
    put_be16(v, (uint16_t)ji->cpca_roll_width);
    pk_attr(&b, CPCA_OP_SET_DOCUMENT, 0x096A, v, 2);                 /* RollWidth */
    {   /* DetailMedia 0x4006: count, then (kind, value) per entry != 2. zJobStart_Start2 @7910, glue_SetBJPDetailMedia @45be0.
         * Roll blank and cut speed only for roll sources (CPCASettings @10000aa42, @10000ac33). */
        uint8_t dm[1 + 2 * 4];
        int roll = (ji->paper_source & IPF_ROLL_SOURCES) != 0, n = 0;
        const struct { int kind, val, rollonly; } e[4] = {
            { 1, ji->pages_drying, 0 }, { 2, ji->scans_drying, 0 }, { 3, ji->roll_blank, 1 }, { 9, ji->cut_speed, 1 } };
        for (int i = 0; i < 4; i++)
            if (e[i].val != 2 && (roll || !e[i].rollonly)) {
                dm[1 + 2 * n] = (uint8_t)e[i].kind;
                dm[2 + 2 * n] = (uint8_t)e[i].val;
                n++;
            }
        dm[0] = (uint8_t)n;
        if (n)
            pk_pdlenv(&b, 0x4006, dm, 1 + 2 * (size_t)n);
    }
    v[0] = (uint8_t)ji->path_mode;
    pk_pdlenv(&b, 0x4014, v, 1);                                     /* SetPathMode */

    c->written += b.len;
    int rc = fwrite(b.data, 1, b.len, c->out) == b.len ? 0 : -1;
    buf_free(&b);
    return rc;
}

int cpca_trailer(cpca_t *c)
{
    if (c->raw)
        return 0;
    uint8_t p[6];
    cpca_packet(c, 0, CPCA_OP_DOCUMENT_END, NULL, 0);
    cpca_packet(c, 0, CPCA_OP_BINDER_END, NULL, 0);
    put_be16(p, 0x0113);                                             /* Impressions (CNG_JobImpressions2 = 1) */
    p[2] = p[3] = p[4] = 0; p[5] = 1;
    cpca_packet(c, 0, CPCA_OP_SET_JOB, p, 6);
    put_be16(p, 0x07D6);                                             /* Size: bytes written before the 0113 packet */
    uint32_t size = (uint32_t)(c->written - (CPCA_HEADER_SIZE + 6));
    p[2] = (uint8_t)(size >> 24); p[3] = (uint8_t)(size >> 16); p[4] = (uint8_t)(size >> 8); p[5] = (uint8_t)size;
    cpca_packet(c, 0, CPCA_OP_SET_JOB, p, 6);
    static const uint8_t job_end[1] = { 0 };
    return cpca_packet(c, 0, CPCA_OP_JOB_END, job_end, 1);
}

int cpca_flush(cpca_t *c, int flush_all, int final)
{
    if (c->raw) {
        if (c->pending.len && fwrite(c->pending.data, 1, c->pending.len, c->out) != c->pending.len)
            return -1;
        c->pending.len = 0;
        return fflush(c->out) == 0 ? 0 : -1;
    }
    while (c->pending.len >= CPCA_MAX_SEND_DATA || ((flush_all || final) && c->pending.len > 0)) {
        size_t n = c->pending.len < CPCA_MAX_SEND_DATA ? c->pending.len : CPCA_MAX_SEND_DATA;
        int last = final && n == c->pending.len;
        /* Flag 0x02 = more data follows; 0x00 on the final chunk (spec-cpca.md section 6). */
        if (write_header(c, last ? 0x00 : 0x02, CPCA_OP_SEND, n + 1) < 0 ||
            fputc(0x01, c->out) == EOF ||
            fwrite(c->pending.data, 1, n, c->out) != n)
            return -1;
        c->written += n + 1;
        buf_consume(&c->pending, n);
    }
    return fflush(c->out) == 0 ? 0 : -1;
}
