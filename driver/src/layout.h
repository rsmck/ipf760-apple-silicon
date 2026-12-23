/*
 * Page layout model shared by ipf760pdftopdl (Canon's garopdftopdf) and rastertoipf760 (Canon's rastertogaro).
 * Both Canon binaries contain the same getScalingInfomation (instruction-identical, checked with capstone) and
 * a get_documentPaperSize that differs only in the rotation step (docs/re/spec-pdftopdf.md, spec-jobsettings.md section 12).
 * Header-only (static functions): each filter is one translation unit, as in the rest of the driver.
 */
#ifndef IPF_LAYOUT_H
#define IPF_LAYOUT_H
#pragma clang diagnostic ignored "-Wunused-function"
#include <cups/cups.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ipf760_tables.h"

#define PS "com.apple.print.PrintSettings."
#define CUSTOM_ID 0x81

typedef struct { int id, type, w, l, m[4]; } paper_t;       /* 0.1 mm; margins left, right, top, bottom */
typedef struct {                                            /* Canon's scaling info (tools/ref/pdfgeom.py) */
    int enabled, mode, value, bleed, roll_w, doc_id, out_id;
    double docW, docH, docL, docB, docIW, docIH, outW, outH, outX, outY, cW, cH;
} scal_t;

static double f32(double x) { return (double)(float)x; }
static double pt(int mm10) { return mm10 * 72.0 / 254.0; }

/* ---- options ----------------------------------------------------------------------------------------------- */
static int nopts;
static cups_option_t *opts;

static int opt_int(const char *key, const char *kind, int *v)
{
    char k[256];
    snprintf(k, sizeof k, "%s..%s.", key, kind);
    const char *s = cupsGetOption(k, nopts, opts);
    if (!s) return -1;
    *v = atoi(s);
    return 0;
}
static int ticket_int(const char *key, int *v) { char k[256]; snprintf(k, sizeof k, PS "%s", key); return opt_int(k, "n", v); }
/* _getOptionValueBoolean @100003f92 (CONFIRMED): key "<key>..b." only, value exactly "true" or "false" (strcmp);
 * anything else, or no key, is a failure and every caller treats it as false. */
static int full_bool(const char *full)
{
    char k[256];
    snprintf(k, sizeof k, "%s..b.", full);
    const char *s = cupsGetOption(k, nopts, opts);
    return s && !strcmp(s, "true");
}
static int ticket_bool(const char *key) { char k[256]; snprintf(k, sizeof k, PS "%s", key); return full_bool(k); }
static int pde_int(const char *key, int *v) { char k[256]; snprintf(k, sizeof k, "jp.co.canon.mcd.%s", key); return opt_int(k, "n", v); }
static int pde_bool(const char *key) { char k[256]; snprintf(k, sizeof k, "jp.co.canon.mcd.%s", key); return full_bool(k); }
/* kOutputPaperRect_v2: PMRect as four array elements ..a.0..n. .. ..a.3..n. (top, left, bottom, right) */
static int ticket_rect(const char *key, double r[4])
{
    for (int i = 0; i < 4; i++) {
        char k[256];
        snprintf(k, sizeof k, PS "%s..a.%d..n.", key, i);
        const char *s = cupsGetOption(k, nopts, opts);
        if (!s) return -1;
        r[i] = atof(s);
    }
    return 0;
}

/* ---- papers ------------------------------------------------------------------------------------------------ */
static void paper_from_entry(const ipf_paper_t *e, paper_t *p)
{
    /* _get_documentPaperSize @1000144b8 + set_boderless_paper / set_oversize_paper (settings.c settings_output_paper) */
    static const int roll[4] = IPF_DEF_MARGIN_ROLL;
    p->id = e->size_id; p->type = e->type; p->w = e->width; p->l = e->length;
    memcpy(p->m, e->margin, sizeof p->m);
    if (e->borderless) for (int i = 0; i < 4; i++) p->m[i] = IPF_FULL_BLEED_MARGIN;
    else if (e->type == 1) memcpy(p->m, roll, sizeof p->m);
    if (e->borderless || e->type == 1) { p->w += p->m[0] + p->m[1]; p->l += p->m[2] + p->m[3]; }
}
/* garo_Comm_getPaperInfo @c0105a00 (GARO_CUPS): the name is first replaced through Canon's alias table
 * (strcmp loop @c0105a60..c0105a85, ipf_paper_alias, generated from the binary); an empty target never matches. */
static const char *paper_alias(const char *name)
{
    for (size_t i = 0; name && i < sizeof ipf_paper_alias / sizeof ipf_paper_alias[0]; i++)
        if (!strcmp(ipf_paper_alias[i][0], name)) return ipf_paper_alias[i][1];
    return name;
}
static int paper_by_name(const char *name, paper_t *p)
{
    name = paper_alias(name);
    for (size_t i = 0; i < sizeof ipf_papers / sizeof ipf_papers[0]; i++)
        if (!strcmp(ipf_papers[i].ppd_name, name)) { paper_from_entry(&ipf_papers[i], p); return 0; }
    double w, h;
    if (sscanf(name, "Custom.%lfx%lf", &w, &h) == 2) {
        static const int roll[4] = IPF_DEF_MARGIN_ROLL;
        p->id = CUSTOM_ID; p->type = 4; p->w = (int)(w * 254.0 / 72.0); p->l = (int)(h * 254.0 / 72.0);
        memcpy(p->m, roll, sizeof p->m);
        return 0;
    }
    return -1;
}
static int paper_by_id(int id, paper_t *p)
{
    for (size_t i = 0; i < sizeof ipf_papers / sizeof ipf_papers[0]; i++)
        if (ipf_papers[i].size_id == id) { paper_from_entry(&ipf_papers[i], p); return 0; }
    return -1;
}
/* _Rotate_PaperRect @100014f99 (CONFIRMED): PDEIsRotate 1 or 2, or a type 7 paper, swaps the paper's width and length;
 * the margins stay as they are. */
static void paper_rotate(paper_t *p, int rotkey)
{
    if (rotkey == 1 || rotkey == 2 || p->type == 7) { int w = p->w; p->w = p->l; p->l = w; }
}

/* The gate of _get_documentPaperSize @1000144b8..1000147ba (CONFIRMED): the document paper comes from
 * jp.co.canon.mcd.OutputPaperNo only when the ticket really scales. */
static int scaling_requested(void)
{
    int fit = 0, mag, mid;
    if (!ticket_bool("kExpansionReduction_v2")) return 0;
    ticket_int("kFitToType_v2", &fit);
    if (ticket_int("kMagnification_v2", &mag) == 0 && fit == 2 && mag == 100) return 0;
    if (!ticket_bool("kPrintExtrakit") && fit == 0 && (ticket_int("kOutputPaperMenuID_v2", &mid) < 0 || mid == -0x65)) return 0;
    return 1;
}

static int pm_mm10(double v) { return (int)(v * 254.0 / 72.0); }     /* cvttsd2si: truncation */

/* _get_documentPaperSize @1000144b8, the whole function (spec-pdftopdf.md 7.4). Returns 0, 1 when Canon's struct stays
 * zero (scaling without jp.co.canon.mcd.OutputPaperNo: Canon's chain then fails, see scaling_info), -1 for an unknown
 * media name (Canon fails; the filter passes the PDF on). */
static int document_paper(const char *media, paper_t *p, int rotkey)
{
    memset(p, 0, sizeof *p);
    if (!scaling_requested()) {
        if (!media || paper_by_name(media, p) < 0) return -1;
        paper_rotate(p, rotkey);
        return 0;
    }
    int no, nd = 1;
    if (pde_int("OutputPaperNo", &no) < 0) return 1;
    if (paper_by_id(no, p) < 0) {
        double paper[4] = { 0, 0, 0, 0 }, page[4] = { 0, 0, 0, 0 };
        memset(p, 0, sizeof *p);
        ticket_int("kNowDriverType", &nd);
        if (nd == 1 && (ticket_rect("kDocumentPaperRect_v2", paper) < 0 || ticket_rect("kDocumentPageRect_v2", page) < 0)) return 1;
        if (nd == 1 || nd == 2) {
            if (nd == 2) { ticket_rect("kDocumentPaperRect_v2", paper); ticket_rect("kDocumentPageRect_v2", page); }
            p->w = pm_mm10(paper[3] - paper[1]); p->l = pm_mm10(paper[2] - paper[0]);
            p->m[0] = pm_mm10(page[1] - paper[1]); p->m[1] = pm_mm10(paper[3] - page[3]);
            p->m[2] = pm_mm10(page[0] - paper[0]); p->m[3] = pm_mm10(paper[2] - page[2]);
        }
    }
    paper_rotate(p, rotkey);
    return 0;
}

static void margins_pt(int type, double m[4])      /* getPaperTypeMarginF @100014a49 */
{
    static const int roll[4] = IPF_DEF_MARGIN_ROLL, cut[4] = IPF_DEF_MARGIN_CUT, fb[4] = { -30, -30, -30, -30 };
    const int *s = type == 3 || type == 7 ? fb : type == 6 ? cut : roll;
    for (int i = 0; i < 4; i++) m[i] = f32(s[i] * 72.0 / 254.0);
}

/* ---- getScalingInfomation @1000135df ----------------------------------------------------------------------- */
static void unscaled(scal_t *t)
{
    t->enabled = 0; t->out_id = t->doc_id;
    t->outW = t->docW; t->outH = t->docH; t->outX = t->docL; t->outY = t->docB; t->cW = t->docIW; t->cH = t->docIH;
}
static int scaling_info(const paper_t *doc, scal_t *t, int cut_source)
{
    memset(t, 0, sizeof *t);
    t->enabled = ticket_bool("kExpansionReduction_v2");
    t->doc_id = t->out_id = doc->id;
    t->docW = pt(doc->w); t->docH = pt(doc->l); t->docL = pt(doc->m[0]); t->docB = pt(doc->m[3]);
    t->docIW = pt(doc->w - doc->m[0] - doc->m[1]); t->docIH = pt(doc->l - doc->m[2] - doc->m[3]);
    if (doc->type == 3 || doc->type == 7) t->bleed = 1;
    unscaled(t);
    t->enabled = ticket_bool("kExpansionReduction_v2");
    if (!t->enabled) return 0;
    int fit, v, extrakit = ticket_bool("kPrintExtrakit");
    if (ticket_int("kFitToType_v2", &fit) < 0) return 1000;
    /* Canon's zero document paper (OutputPaperNo missing): the content height is NaN, the output PDF's media box gets
     * height 0 and rastertogaro quits on media=Custom.<w>x0.000000. Refuse the same job. */
    if (doc->w <= 0 || doc->l <= 0) return 2000;
    if (fit == 2) {
        t->mode = 3;
        if (ticket_int("kMagnification_v2", &t->value) < 0) return 1000;
    } else if (fit == 1) {
        t->mode = 2;
        if (ticket_int("kRollPaperWidth_v2", &t->roll_w) < 0) return 1000;
    } else if (fit != 0 || extrakit) {
        t->mode = 1;
    } else {
        if (ticket_int("kOutputPaperMenuID_v2", &v) < 0 || v == -0x65) { unscaled(t); return 0; }
        t->mode = 1;
    }
    t->bleed = t->mode == 3 ? 0 : ticket_bool("kNoFramePrint_v2");
    if (t->mode == 3 && t->value == 100) { unscaled(t); return 0; }
    double docIW = t->docIW, docIH = t->docIH, m[4];
    if (t->mode == 3) {
        double sc = t->value / 100.0;
        t->out_id = CUSTOM_ID;
        double outW = sc * t->docW, outH = sc * t->docH;
        if (doc->type == 1) {
            margins_pt(1, m);
            double iw = (t->docW - (m[1] + m[0])) * sc, ih = (t->docH - (m[2] + m[3])) * sc;
            t->outW = (m[1] + m[0]) + iw; t->outH = (m[2] + m[3]) + ih; t->outX = m[0]; t->outY = m[3]; t->cW = iw; t->cH = ih;
        } else {
            margins_pt(doc->type == 6 || cut_source ? 6 : 0, m);
            double iwo = outW - (m[1] + m[0]), iho = outH - (m[2] + m[3]), r1 = iwo / docIW, r2 = iho / docIH;
            double cW = iwo, cH = iho, x = m[0], y = m[3];
            if (r1 != r2) {
                double mn = r1 < r2 ? r1 : r2;
                if (r2 <= r1) { cW = docIW * mn; x = (iwo - cW) * 0.5 + m[0]; }
                else { cH = docIH * mn; y = (iho - cH) * 0.5 + m[3]; }
            }
            t->outW = outW; t->outH = outH; t->outX = x; t->outY = y; t->cW = cW; t->cH = cH;
        }
        return 0;
    }
    if (t->mode == 2) {
        margins_pt(t->bleed ? 3 : 0, m);
        t->out_id = CUSTOM_ID;
        t->outW = t->roll_w * 72.0 / 254.0;
        t->cW = t->outW - (m[0] + m[1]);
        t->cH = (t->cW / docIW) * docIH;
        t->outH = (m[2] + m[3]) + t->cH; t->outX = m[0]; t->outY = m[3];
        return 0;
    }
    /* mode 1: fit to the output paper */
    int oid, rot = 0;
    double rect[4];
    paper_t out;
    if (ticket_int("kOutputPaperID_v2", &oid) < 0) return 1000;
    t->out_id = oid;
    if (paper_by_id(oid, &out) < 0) out.type = 0;
    if (ticket_rect("kOutputPaperRect_v2", rect) < 0) return 1000;
    pde_int("PDEIsRotate", &rot);
    double ow, oh;
    if (doc->type != 7 && rot != 1 && rot != 2 && out.type != 7) { ow = rect[3] - rect[1]; oh = rect[2] - rect[0]; }
    else { ow = rect[2] - rect[0]; oh = rect[3] - rect[1]; }
    margins_pt(out.type, m);
    if (out.type == 1) { ow += m[0] + m[1]; oh += m[3] + m[2]; }
    if (t->doc_id == t->out_id && t->doc_id != CUSTOM_ID) { unscaled(t); return 0; }
    double iwo = ow - (m[0] + m[1]), iho = oh - (m[3] + m[2]), r1 = iwo / docIW, r2 = iho / docIH, cW, cH, x, y;
    if (!t->bleed) {
        double mn = r1 <= r2 ? r1 : r2;
        cW = iwo; cH = iho; x = m[0]; y = m[3];
        if (r1 <= r2) { cH = mn * docIH; y = (iho - cH) * 0.5 + m[3]; }
        else { cW = docIW * mn; x = (iwo - cW) * 0.5 + m[0]; }
    } else {
        double mx = r1 <= r2 ? r2 : r1;
        if (r2 < r1) { cW = iwo; cH = mx * docIH; x = m[0]; y = (oh - iho) * 0.5 + (iho - cH) * 0.5; }
        else { cW = mx * docIW; cH = iho; x = (ow - iwo) * 0.5 + (iwo - cW) * 0.5; y = m[3]; }
    }
    t->outW = ow; t->outH = oh; t->outX = x; t->outY = y; t->cW = cW; t->cH = cH;
    return 0;
}


/* ---- rastertogaro: document paper, output paper ----------------------------------------------------------------- */

/* getPaperType @10000f3d6 (CONFIRMED, capstone): 1 only for kPaperSource_v2 0x80 or 0x2000 (the 0x10, 0xF1 and 0 branches jump
 * to the 0 return; absent key = 0). Both Canon binaries have the same function. */
static int layout_cut_source(void)
{
    int s;
    return ticket_int("kPaperSource_v2", &s) == 0 && (s == 0x80 || s == 0x2000);
}

/* set_customPaperSize @10000f464 (CONFIRMED): ppdPageSize(PPD, name) gives the size as FLOATS in points, the paper size is
 * (int)(float x 254 / 72) (cvttsd2si), raised to GARO_CustomSizeMin (getDriverSupportedPaperSize: 1000 x 2032, width and length)
 * and cut at 10 x the roll / cut sheet maximum, margins = the default roll (cut: cut sheet) margins. The struct id and type stay 0.
 * cups ppdPageSize parses "Custom.<w>x<l>[unit]" (pt default, in cm mm m ft). */
static int layout_parse_custom(const char *name, float *w, float *l)
{
    double a, b;
    int n = 0;
    if (!name || strncmp(name, "Custom.", 7) || sscanf(name + 7, "%lfx%lf%n", &a, &b, &n) < 2) return -1;
    const char *u = name + 7 + n;
    double f = !strncmp(u, "in", 2) ? 72.0 : !strncmp(u, "cm", 2) ? 72.0 / 2.54 : !strncmp(u, "mm", 2) ? 72.0 / 25.4 :
               !strncmp(u, "ft", 2) ? 864.0 : *u == 'm' ? 72.0 / 0.0254 : 1.0;
    *w = (float)(a * f); *l = (float)(b * f);
    return 0;
}
static void layout_custom_paper(float wpt, float lpt, int cut, paper_t *p)
{
    static const int roll[4] = IPF_DEF_MARGIN_ROLL, cutm[4] = IPF_DEF_MARGIN_CUT;
    memset(p, 0, sizeof *p);
    /* id 0x81, CPCA 0x13, CUSTOM, type 4: what garo_Comm_getPaperInfo leaves for a name not in the XML (the same fill as
     * garo_Comm_getPaperInfo2 @c0105ea6; CONFIRMED by Canon's GARO_PaperSizeInfoStruct of captures/canon-debug-ab/custom_roll) */
    p->id = CUSTOM_ID; p->type = 4;
    p->w = (int)((double)wpt * 254.0 / 72.0);
    p->l = (int)((double)lpt * 254.0 / 72.0);
    /* garo_Comm_getDriverSupportedPaperSize(id, NULL, &min) @10000f532: GARO_CustomSizeMin [width, length]; length then
     * width raised to it (@10000f537..10000f550, unsigned compares) */
    if ((unsigned)p->l < IPF_CUSTOM_MIN_LENGTH) p->l = IPF_CUSTOM_MIN_LENGTH;
    if ((unsigned)p->w < IPF_CUSTOM_MIN_WIDTH) p->w = IPF_CUSTOM_MIN_WIDTH;
    /* cut sheet: getCutSheetMaxLength / MaxWidth @10000f569..10000f573, else the roll maxima @10000f582..10000f58c;
     * each x 10 (add + lea x5 @10000f591..10000f598) */
    int maxl = cut ? IPF_CUT_MAX_LENGTH : IPF_ROLL_MAX_LENGTH, maxw = cut ? IPF_CUT_MAX_WIDTH : IPF_ROLL_MAX_WIDTH;
    if (p->l > 10 * maxl) p->l = 10 * maxl;
    if (p->w > 10 * maxw) p->w = 10 * maxw;
    memcpy(p->m, cut ? cutm : roll, sizeof p->m);
}
static const ipf_paper_t *layout_entry(const char *name)
{
    name = paper_alias(name);                 /* garo_Comm_getPaperInfo, as in paper_by_name */
    for (size_t i = 0; name && i < sizeof ipf_papers / sizeof ipf_papers[0]; i++)
        if (!strcmp(ipf_papers[i].ppd_name, name)) return &ipf_papers[i];
    return NULL;
}

/* rastertogaro _get_documentPaperSize @1000170ca (CONFIRMED, capstone; the scaling gate and the scaling branch are those of
 * garopdftopdf, the no-scaling branch and the rotation differ):
 *   no scaling: GARO_SRCMediaSizeName, else media, else PageSize (none: struct stays zero);
 *     SRC name found in PaperInfoiPF760.xml: the raw entry (no _BL / _OS adjustment, no rotation); not found: set_customPaperSize
 *     media / PageSize name found: _BL (type 3, 7) / _OS (type 1) adjustment, no rotation; not found: set_customPaperSize
 *   scaling:    jp.co.canon.mcd.OutputPaperNo, as garopdftopdf, then _Rotate_PaperRect (PDEIsRotate 1, 2 or a type 7 paper)
 * hdr_name / hdr_pt = the raster header's page size name and size in points, used only when none of the three options exists
 * (the named-page tests of tests/run_tests.py hand the filter no `media` option). Returns 0, or 1 when the struct stays zero. */
static int document_paper_rtg(const char *hdr_name, const float hdr_pt[2], paper_t *p, int rotkey)
{
    memset(p, 0, sizeof *p);
    int cut = layout_cut_source();
    if (!scaling_requested()) {
        const char *src = cupsGetOption("jp.co.canon.garo.cups.Settings.GARO_SRCMediaSizeName", nopts, opts);
        const char *name = src ? src : cupsGetOption("media", nopts, opts);
        if (!name) name = cupsGetOption("PageSize", nopts, opts);
        if (!name) name = hdr_name;
        const ipf_paper_t *e = layout_entry(name);
        float w, l;
        if (e && src) {                       /* raw entry */
            p->id = e->size_id; p->type = e->type; p->w = e->width; p->l = e->length;
            memcpy(p->m, e->margin, sizeof p->m);
        } else if (e) {
            paper_from_entry(e, p);
        } else if (layout_parse_custom(name, &w, &l) == 0) {
            layout_custom_paper(w, l, cut, p);
        } else if (hdr_pt && name == hdr_name) {
            layout_custom_paper(hdr_pt[0], hdr_pt[1], cut, p);
        } else return 1;                      /* NOT READ: a name that is neither in the XML nor "Custom.": ppdPageSize gives the PPD's size */
        return 0;
    }
    int no, nd = 1;
    if (pde_int("OutputPaperNo", &no) < 0) return 1;
    if (paper_by_id(no, p) < 0) {
        double paper[4] = { 0, 0, 0, 0 }, page[4] = { 0, 0, 0, 0 };
        memset(p, 0, sizeof *p);
        ticket_int("kNowDriverType", &nd);
        if (nd == 1 && (ticket_rect("kDocumentPaperRect_v2", paper) < 0 || ticket_rect("kDocumentPageRect_v2", page) < 0)) return 1;
        if (nd == 1 || nd == 2) {
            if (nd == 2) { ticket_rect("kDocumentPaperRect_v2", paper); ticket_rect("kDocumentPageRect_v2", page); }
            p->w = pm_mm10(paper[3] - paper[1]); p->l = pm_mm10(paper[2] - paper[0]);
            p->m[0] = pm_mm10(page[1] - paper[1]); p->m[1] = pm_mm10(paper[3] - page[3]);
            p->m[2] = pm_mm10(page[0] - paper[0]); p->m[3] = pm_mm10(paper[2] - page[2]);
        }
    }
    paper_rotate(p, rotkey);
    return 0;
}

/* What createJobInfo @100012384..100012630 takes from getScalingInfomation for the OUTPUT paper (GARO_OutputPaperSizeInfoStruct):
 * the paper id (+0x18 document id when scaling is off, +0x1c output id when on), the size in points (+0x38 / +0x40 or +0x78 / +0x80),
 * the borderless flag (+0x0c) and getPaperType (+0xa8). `rot` is GARO_RotatePageValue (0, 90, 180, 270). */
typedef struct {
    const ipf_paper_t *entry;      /* PaperInfoiPF760.xml entry of the id; NULL = getPaperInfo2 returns 0x2742 (custom size) */
    double w_pt, h_pt;
    int bleed, cut, rot;
} layout_out_t;

static int layout_rotation(void)       /* createJobInfo @1000103e5..1000104b5 */
{
    int r = 0, r180 = pde_bool("Rotate180");
    pde_int("PDEIsRotate", &r);
    return !r180 ? (r == 1 ? 90 : r == 2 ? 270 : 0) : (r == 1 ? 270 : r == 2 ? 90 : 180);
}

/* Returns 0, or -1 when getScalingInfomation fails (Canon then leaves the struct zero; not reproduced: the caller keeps the page). */
static int layout_rtg_output(const char *hdr_name, const float hdr_pt[2], layout_out_t *o)
{
    paper_t doc;
    scal_t t;
    int rot = layout_rotation(), rk = 0;
    pde_int("PDEIsRotate", &rk);
    memset(o, 0, sizeof *o);
    if (document_paper_rtg(hdr_name, hdr_pt, &doc, rk) != 0 || scaling_info(&doc, &t, layout_cut_source()) != 0) return -1;
    int id = t.enabled ? t.out_id : t.doc_id;
    for (size_t i = 0; i < sizeof ipf_papers / sizeof ipf_papers[0]; i++)
        if (ipf_papers[i].size_id == id) { o->entry = &ipf_papers[i]; break; }
    o->w_pt = t.enabled ? t.outW : t.docW;
    o->h_pt = t.enabled ? t.outH : t.docH;
    o->bleed = t.bleed;
    o->cut = layout_cut_source();
    o->rot = rot;
    return 0;
}

#endif
