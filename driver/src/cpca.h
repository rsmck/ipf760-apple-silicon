/*
 * CPCA job envelope used by Canon imagePROGRAF printers.
 *
 * Every packet is a 20-byte big-endian header followed by a parameter area.
 * The GARO print data travels inside Send packets. See docs/re/spec-pipeline.md
 * section 2.3 for the layout this mirrors (libcanon_cpca z_make_header).
 */
#ifndef IPF_CPCA_H
#define IPF_CPCA_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <time.h>

#include "buf.h"
#include "settings.h"

enum {
    CPCA_OP_SET_JOB        = 0x0012,
    CPCA_OP_SET_BINDER     = 0x0015,
    CPCA_OP_SET_PDLENV     = 0x001D,
    CPCA_OP_JOB_END        = 0x0013,
    CPCA_OP_BINDER_START   = 0x0014,
    CPCA_OP_BINDER_END     = 0x0016,
    CPCA_OP_DOCUMENT_START = 0x0017,
    CPCA_OP_SET_DOCUMENT   = 0x0018,
    CPCA_OP_DOCUMENT_END   = 0x0019,
    CPCA_OP_SEND           = 0x001A,
    CPCA_OP_JOB_START2     = 0x006B,
};

/* SetDocument attribute IDs (spec-pipeline.md section 3). */
enum {
    CPCA_ATTR_COPIES        = 0x07D7,
    CPCA_ATTR_PRINT_QUALITY = 0x07FA,
    CPCA_ATTR_COLOR_MODE    = 0x0838,
    CPCA_ATTR_CUTTING_TYPE  = 0x08A9,
    CPCA_ATTR_BORDERLESS    = 0x0969,
};

#define CPCA_HEADER_SIZE   20
#define CPCA_MAX_SEND_DATA 0xFFDF /* 65 503 data bytes per Send packet, as Canon */

typedef struct {
    FILE    *out;
    uint16_t seq;     /* packet sequence field; Canon's driver keeps it at 1 */
    buf_t    pending; /* GARO bytes not yet framed into Send packets */
    int      raw;     /* test mode: send plain GARO, no CPCA packets */
    size_t   written; /* bytes of packets written so far (Canon ctx+0x40, used for the 07D6 job size) */
} cpca_t;

void cpca_init(cpca_t *c, FILE *out);
void cpca_free(cpca_t *c);

/* Write one packet with the next sequence number. */
int cpca_packet(cpca_t *c, uint8_t flags, uint16_t opcode, const uint8_t *param, size_t len);

/* SetDocument with a 1- or 2-byte value. */
int cpca_set_document_u8(cpca_t *c, uint16_t attr, uint8_t value);
int cpca_set_document_u16(cpca_t *c, uint16_t attr, uint16_t value);

/* What the CPCA prologue depends on (spec-cpca.md sections 4 and 5). */
typedef struct {
    const jobinfo_t *ji;
    const char *title;   /* CUPS job title (UTF-8) */
    const char *host;    /* gethostname() */
    unsigned jobid;      /* CUPS job id -> ClientJobID */
    int jobgroup;        /* GARO_CPCA_JobgroupID (media database) */
    time_t when;         /* job start, UTC */
} cpca_job_t;

/* Packets before the first Send: JobStart2 .. SetPathMode. */
int cpca_prologue(cpca_t *c, const cpca_job_t *j);
/* DocumentEnd, BinderEnd, SetJob Impressions, SetJob Size, JobEnd (after the final Send). */
int cpca_trailer(cpca_t *c);

/*
 * Frame pending GARO bytes into Send packets. With final == 0 only full
 * packets are sent unless flush_all is set; final == 1 sends everything and
 * marks the last packet as the end of the data.
 */
int cpca_flush(cpca_t *c, int flush_all, int final);

#endif
