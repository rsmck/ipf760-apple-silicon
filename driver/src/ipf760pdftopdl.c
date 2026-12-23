/*
 * ipf760pdftopdl: CUPS filter application/pdf -> printer. Native counterpart of Canon's garopdftopdl + garopdftopdf
 * (docs/re/spec-pdftopdf.md, reference model tools/ref/pdfgeom.py).
 *
 * Like garopdftopdf it
 *   1. reads the job's PDF,
 *   2. applies the page transform (scaling, rotation, flip) with CoreGraphics when the job asks for one, otherwise
 *      hands the PDF over unchanged (garopdftopdf @100001f4e: no scaling, no rotation, no flip -> input path),
 *   3. rewrites the options (media=Custom.WxH, GARO_SRCMediaSizeName) after a transform,
 *   4. runs Apple's cgpdftoraster on the PDF and pipes its raster into rastertoipf760 (the two children and the pipe
 *      of garopdftopdf main @100002cfa..100002f6e).
 *
 * Usage (CUPS): ipf760pdftopdl job user title copies options [file]
 * Test overrides: IPF760_CGPDFTORASTER, IPF760_RASTERFILTER (programs of step 4), IPF760_XFORM_ONLY=<out.pdf>
 * (write the transformed PDF there and stop).
 */
#include <ApplicationServices/ApplicationServices.h>
#include <cups/cups.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ipf760_tables.h"

#include "layout.h"

/* ---- pdfTransform_Execute2 @100004d8b + pdftopdf_Transform2 @100005354 ------------------------------------- */
typedef struct { double W, H, L, B, IW, IH, oW, oH, oX, oY, cW, cH; int on; } blk_t;

static void execute2_adjust(const scal_t *t, int doc_special, int out_bleed, int source, blk_t *T)
{
    static const int roll[4] = IPF_DEF_MARGIN_ROLL, cut[4] = IPF_DEF_MARGIN_CUT, fbi[4] = { -30, -30, -30, -30 };
    T->W = t->docW; T->H = t->docH; T->L = t->docL; T->B = t->docB; T->IW = t->docIW; T->IH = t->docIH;
    T->oW = t->outW; T->oH = t->outH; T->oX = t->outX; T->oY = t->outY; T->cW = t->cW; T->cH = t->cH; T->on = t->enabled;
    if (!T->on) { T->oW = T->W; T->oH = T->H; T->oX = T->L; T->oY = T->B; T->cW = T->IW; T->cH = T->IH; }
    if (doc_special) { T->W = T->IW; T->H = T->IH; T->L = 0; T->B = 0; }
    if (out_bleed) {
        double fb[4];
        for (int i = 0; i < 4; i++) fb[i] = f32(fbi[i] * 72.0 / 254.0);
        const int *r = source == 0x10 || source == 0x80 || source == 0x2000 ? cut : roll;
        T->oW += (r[0] + r[1]) * 72.0 / 254.0 - (fb[1] + fb[0]);
        T->oH += (r[2] + r[3]) * 72.0 / 254.0 - (fb[3] + fb[2]);
        T->oX += r[0] * 72.0 / 254.0 - fb[0];
        T->oY += r[3] * 72.0 / 254.0 - fb[3];
    }
}

static CGAffineTransform xlate(CGAffineTransform t, double x, double y) { return CGAffineTransformTranslate(t, x, y); }

static CGAffineTransform final_translate(CGAffineTransform t, int land, int orient, int flip, int mapping, double s,
                                         const blk_t *T, double o_top, double o_right)
{
    double fx, d13;
    if (land) {
        if (orient == 4) { double d12 = mapping == 2 && flip ? o_top : T->oY; fx = f32(d12 / s); d13 = o_right; }
        else { d13 = T->oX; fx = f32(o_top / s); }
    } else {
        fx = f32(T->oX / s);
        d13 = orient == 1 ? T->oY : o_top;
    }
    return xlate(t, fx, f32(d13 / s));
}

/* Returns the media box (A x B) and the matrix passed to CGContextConcatCTM; *flipmode: 0 none, 1 (TranslateCTM(0,h);
 * ScaleCTM(1,-1)), 2 (TranslateCTM(w,0); ScaleCTM(-1,1)). */
static CGAffineTransform transform2(const blk_t *T, int rot, int flip, int orient, int mapping, double o_extra_doc,
                                    double o_extra_out, double *mbA, double *mbB, int *flipmode)
{
    int land = orient == 4 || orient == 2;
    double A = land ? T->oH : T->oW, B = land ? T->oW : T->oH, s = 1.0, sx = 1.0;
    if (T->on) {
        sx = f32((T->oW + o_extra_out) / (T->W + o_extra_doc));
        s = f32(T->cW / T->IW);
        if (sx == 1.0) sx = f32((o_extra_out + T->oH) / (o_extra_doc + T->H));
        if (s == 1.0) s = f32(T->cH / T->IH);
    }
    int scaled = sx != 1.0;
    double right = (T->W - T->L) - T->IW, top = (T->H - T->B) - T->IH;
    double o_right = (T->oW - T->oX) - T->cW, o_top = (T->oH - T->oY) - T->cH;
    CGAffineTransform t = CGAffineTransformIdentity;
    if (rot == 270) {
        double d3, d13;
        t = xlate(t, 0.0, B);
        t = CGAffineTransformRotate(t, M_PI / 2);
        if (scaled) t = CGAffineTransformScale(t, s, s);
        t = xlate(t, -f32(B / s + T->B), -f32(A / s + T->L));
        if (land) { if (orient == 4) { d13 = T->oX; d3 = o_top; } else { d3 = T->oY; d13 = o_right; } }
        else { d3 = T->oX; d13 = T->oY; }
        t = xlate(t, f32(d13 / s), f32(d3 / s));
    } else if (rot == 180) {
        t = CGAffineTransformRotate(t, M_PI);
        if (scaled) t = CGAffineTransformScale(t, s, s);
        t = xlate(t, -f32(A / s + T->L), -f32(B / s + T->B));
        t = final_translate(t, land, orient, flip, mapping, s, T, o_top, o_right);
    } else if (rot == 90) {
        double d3, d12, d13;
        t = xlate(t, 0.0, B);
        t = CGAffineTransformRotate(t, -M_PI / 2);
        if (scaled) t = CGAffineTransformScale(t, s, s);
        if (land) {
            if (!flip) {
                if (orient != 4) t = xlate(t, -f32(right), -f32(T->B));
                else t = xlate(t, -f32(T->L), -f32(top));
            } else {
                if (orient != 4) t = xlate(t, -f32(T->L), -f32(T->B));
                else t = xlate(t, -f32(right), -f32(top));
            }
            if (orient == 4) { d13 = T->oX; d3 = o_top; } else { d3 = T->oY; d13 = o_right; }
        } else {
            d12 = flip ? right : T->L;
            t = xlate(t, -f32(T->B), -f32(d12));
            d3 = T->oX; d13 = T->oY;
        }
        t = xlate(t, f32(d13 / s), f32(d3 / s));
    } else {
        if (scaled) t = CGAffineTransformScale(t, s, s);
        double tx, d12;
        if (land) { tx = -f32(top); d12 = (!flip || orient != 4) ? right : T->L; }
        else { tx = -f32(T->L); d12 = T->B; }
        t = xlate(t, tx, -f32(d12));
        t = final_translate(t, land, orient, flip, mapping, s, T, o_top, o_right);
    }
    *mbA = A; *mbB = B;
    *flipmode = flip ? (land ? 1 : 2) : 0;
    return t;
}

/* ---- PDF output ------------------------------------------------------------------------------------------- */
static int write_pdf(const char *in, const char *out, const blk_t *T, int rot, int flip, int orient, int mapping,
                     double ex_doc, double ex_out)
{
    CFStringRef si = CFStringCreateWithCString(NULL, in, kCFStringEncodingUTF8);
    CFStringRef so = CFStringCreateWithCString(NULL, out, kCFStringEncodingUTF8);
    CFURLRef ui = CFURLCreateWithFileSystemPath(NULL, si, kCFURLPOSIXPathStyle, false);
    CFURLRef uo = CFURLCreateWithFileSystemPath(NULL, so, kCFURLPOSIXPathStyle, false);
    CFRelease(si); CFRelease(so);
    CGPDFDocumentRef doc = CGPDFDocumentCreateWithURL(ui);
    if (!doc) { fputs("ERROR: ipf760pdftopdl: cannot open the PDF\n", stderr); return -1; }
    size_t pages = CGPDFDocumentGetNumberOfPages(doc);
    CGRect src = CGPDFPageGetBoxRect(CGPDFDocumentGetPage(doc, 1), kCGPDFMediaBox);
    double A, B;
    int fm;
    CGAffineTransform t = transform2(T, rot, flip, orient, mapping, ex_doc, ex_out, &A, &B, &fm);
    fprintf(stderr, "DEBUG: ipf760pdftopdl media %.6f %.6f ctm %.6f %.6f %.6f %.6f %.6f %.6f flip %d src %.4f %.4f\n", A, B,
            t.a, t.b, t.c, t.d, t.tx, t.ty, fm, src.size.width, src.size.height);
    CGRect mb = CGRectMake(0, 0, A, B);
    CGContextRef ctx = CGPDFContextCreateWithURL(uo, &mb, NULL);
    if (!ctx) { fputs("ERROR: ipf760pdftopdl: cannot create the output PDF\n", stderr); return -1; }
    for (size_t p = 1; p <= pages; p++) {
        CGContextBeginPage(ctx, &mb);
        CGContextSaveGState(ctx);
        CGContextConcatCTM(ctx, t);
        if (fm == 1) { CGContextTranslateCTM(ctx, 0, src.size.height); CGContextScaleCTM(ctx, 1, -1); }
        else if (fm == 2) { CGContextTranslateCTM(ctx, src.size.width, 0); CGContextScaleCTM(ctx, -1, 1); }
        CGContextDrawPDFPage(ctx, CGPDFDocumentGetPage(doc, p));
        CGContextRestoreGState(ctx);
        CGContextEndPage(ctx);
    }
    CGContextRelease(ctx);
    CGPDFDocumentRelease(doc);
    CFRelease(ui); CFRelease(uo);
    return 0;
}

/* ---- PPD options -> the ticket keys Canon's print dialog would write ------------------------------------------ */
/* A key already in the options (a Canon ticket) always wins over a PPD choice. The derived keys are added to the option
 * list the code above reads, so the transform has one source. All of them are also handed on to the raster filter:
 * in Canon's chain they are in the job's options already, and createNewcupsOption copies every option, so
 * rastertogaro reads them too (its getScalingInfomation / get_documentPaperSize pick the output paper from them). */
static char fwd[32][160];
static int nfwd;

static void add_key(const char *k, const char *v, int forward)
{
    (void)forward;
    if (cupsGetOption(k, nopts, opts)) return;
    nopts = cupsAddOption(k, v, nopts, &opts);
    if (nfwd < 32) snprintf(fwd[nfwd++], sizeof fwd[0], "%s=%s", k, v);
}

/* get_pdfrect @100006c79: page 1 media box of a PDF file */
static CGRect pdf_rect(const char *path)
{
    CFStringRef s = CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8);
    CFURLRef u = CFURLCreateWithFileSystemPath(NULL, s, kCFURLPOSIXPathStyle, false);
    CGPDFDocumentRef d = CGPDFDocumentCreateWithURL(u);
    CGRect r = CGRectZero;
    if (d) {
        r = CGPDFPageGetBoxRect(CGPDFDocumentGetPage(d, 1), kCGPDFMediaBox);
        CGPDFDocumentRelease(d);
    }
    CFRelease(u);
    CFRelease(s);
    return r;
}
static void add_tkey(const char *key, const char *kind, const char *v, int forward)
{
    char k[256];
    snprintf(k, sizeof k, PS "%s..%s.", key, kind);
    add_key(k, v, forward);
}
static void add_rect(const char *key, double top, double left, double bottom, double right)
{
    double r[4] = { top, left, bottom, right };
    for (int i = 0; i < 4; i++) {
        char k[256], v[64];
        snprintf(k, sizeof k, PS "%s..a.%d..n.", key, i);
        snprintf(v, sizeof v, "%f", r[i]);
        add_key(k, v, 0);
    }
}
static const ipf_paper_t *entry_by_name(const char *name)
{
    for (size_t i = 0; name && i < sizeof ipf_papers / sizeof ipf_papers[0]; i++)
        if (!strcmp(ipf_papers[i].ppd_name, name)) return &ipf_papers[i];
    return NULL;
}

/* CNRotate, CNMirror (Transform2), CNScaling / CNScalePercent / CNRollWidth / CNFitPaperSize / CNNoFrame
 * (getScalingInfomation, spec-pdftopdf.md section 7.2: the keys the print dialog writes). */
static void apply_ppd_options(const char *media)
{
    const char *v = cupsGetOption("CNRotate", nopts, opts);
    if (v && strcmp(v, "None") && !cupsGetOption("jp.co.canon.mcd.PDEIsRotate..n.", nopts, opts) &&
        !cupsGetOption("jp.co.canon.mcd.Rotate180..b.", nopts, opts)) {
        if (!strcmp(v, "Rotate90")) add_key("jp.co.canon.mcd.PDEIsRotate..n.", "1", 0);
        else if (!strcmp(v, "Rotate270")) add_key("jp.co.canon.mcd.PDEIsRotate..n.", "2", 0);
        else if (!strcmp(v, "Rotate180")) add_key("jp.co.canon.mcd.Rotate180..b.", "true", 0);
    }
    v = cupsGetOption("CNMirror", nopts, opts);
    if (v && !strcmp(v, "True")) add_key("jp.co.canon.mcd.FlipHorizontal..b.", "true", 0);

    const char *sc = cupsGetOption("CNScaling", nopts, opts);
    char k[256];
    snprintf(k, sizeof k, PS "kExpansionReduction_v2..b.");
    if (!sc || !strcmp(sc, "None") || cupsGetOption(k, nopts, opts) ||
        cupsGetOption(PS "kFitToType_v2..n.", nopts, opts)) return;
    char num[32];
    add_tkey("kExpansionReduction_v2", "b", "true", 1);
    if (!strcmp(sc, "FitRoll")) {
        add_tkey("kFitToType_v2", "n", "1", 1);
        v = cupsGetOption("CNRollWidth", nopts, opts);
        for (size_t i = 0; v && i < sizeof ipf_rolls / sizeof ipf_rolls[0]; i++)
            if (!strcmp(ipf_rolls[i].name, v)) {
                snprintf(num, sizeof num, "%d", ipf_rolls[i].width);
                add_tkey("kRollPaperWidth_v2", "n", num, 1);
            }
    } else if (!strcmp(sc, "Percent")) {
        add_tkey("kFitToType_v2", "n", "2", 1);
        v = cupsGetOption("CNScalePercent", nopts, opts);
        add_tkey("kMagnification_v2", "n", v ? v : "100", 0);
    } else if (!strcmp(sc, "FitPaper")) {
        const ipf_paper_t *out = entry_by_name(cupsGetOption("CNFitPaperSize", nopts, opts));
        add_tkey("kFitToType_v2", "n", "0", 1);
        if (out) {
            /* kOutputPaperID_v2 = the PPD paper's GARO_PaperSizeID, kOutputPaperMenuID_v2 any menu index (-101 = none),
             * kOutputPaperRect_v2 = the paper's rectangle in points (top, left, bottom, right) */
            snprintf(num, sizeof num, "%d", out->size_id);
            add_tkey("kOutputPaperID_v2", "n", num, 0);
            add_tkey("kOutputPaperMenuID_v2", "n", "0", 0);
            add_rect("kOutputPaperRect_v2", 0, 0, out->length * 72.0 / 254.0, out->width * 72.0 / 254.0);
        }
    }
    v = cupsGetOption("CNNoFrame", nopts, opts);
    if (v && !strcmp(v, "True")) add_tkey("kNoFramePrint_v2", "b", "true", 0);
    /* The document paper of a scaled job is jp.co.canon.mcd.OutputPaperNo (validate update_PaperHandling writes the page
     * format's PPD paper id, 0x80 for a non-PPD page) and, for such a page, the PM rects. */
    const ipf_paper_t *doc = entry_by_name(media);
    snprintf(num, sizeof num, "%d", doc ? doc->size_id : 0x80);
    add_key("jp.co.canon.mcd.OutputPaperNo..n.", num, 0);
    add_key("jp.co.canon.mcd.DocumentPaperNo..n.", num, 0);
    double w, h;
    if (!doc && media && sscanf(media, "Custom.%lfx%lf", &w, &h) == 2) {
        double m = 30 * 72.0 / 254.0 + 1e-9;      /* 3 mm roll margin; the nudge keeps pm_mm10's truncation at 30 */
        add_rect("kDocumentPaperRect_v2", 0, 0, h, w);
        add_rect("kDocumentPageRect_v2", m, m, h - m, w - m);
    }
}

/* ---- main ------------------------------------------------------------------------------------------------- */
static int copy_to(int in, const char *path)
{
    int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    char buf[65536];
    ssize_t n;
    if (out < 0) return -1;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)n) != n) { close(out); return -1; }
    close(out);
    return n < 0 ? -1 : 0;
}

int main(int argc, char *argv[])
{
    if (argc < 6 || argc > 7) {
        fputs("Usage: ipf760pdftopdl job user title copies options [file]\n", stderr);
        return 1;
    }
    const char *input = argc == 7 ? argv[6] : NULL;
    char tmpin[1024] = "", tmpout[1024] = "";
    if (!input) {
        int fd = cupsTempFd(tmpin, sizeof tmpin);
        if (fd < 0 || copy_to(0, tmpin) < 0) { fputs("ERROR: ipf760pdftopdl: cannot spool the input\n", stderr); return 1; }
        close(fd);
        input = tmpin;
    }
    nopts = cupsParseOptions(argv[5], 0, &opts);

    /* paper, rotation, flip, orientation (main @100001d9d..100001f0a) */
    const char *media = cupsGetOption("media", nopts, opts);
    const char *psz = cupsGetOption("PageSize", nopts, opts);
    paper_t doc;
    int rotkey = 0, orient = 1, source = 0x200, mapping = 1;
    if (!media) media = psz;
    apply_ppd_options(media);
    int rot180 = pde_bool("Rotate180"), flip = pde_bool("FlipHorizontal");
    pde_int("PDEIsRotate", &rotkey);
    int dp = document_paper(media, &doc, rotkey);
    if (dp < 0 && media && strncmp(media, "Custom.", 7)) {
        /* A name not in PaperInfoiPF760.xml goes to set_customPaperSize @100004704, which calls ppdPageSize(PPD, name)
         * @10000477d and reads [rax+0x30] @100004785 with no NULL check: for a name the PPD does not list, garopdftopdf
         * crashes (SIGSEGV at 0x30, seen 2026-12-23 in the papersize sweep, media=Letter) and Canon's chain prints nothing. */
        fprintf(stderr, "ERROR: page size %s is not an iPF760 paper size\n", media);
        return 1;
    }
    if (dp < 0) goto passthrough;      /* Custom.WxL: set_customPaperSize gets its size from ppdPageSize */
    int rot = !rot180 ? (rotkey == 1 ? 90 : rotkey == 2 ? 270 : 0) : (rotkey == 1 ? 270 : rotkey == 2 ? 90 : 180);
    const char *ori = cupsGetOption("orientation-requested", nopts, opts);
    if (ori) { int o = atoi(ori); orient = o == 4 ? 4 : o == 5 ? 2 : o == 6 ? 3 : 1; }
    if (ticket_int("kPaperSource_v2", &source) < 0) source = 0x200;
    else if (source == 0xF1) source = 0x400; else if (source == 0) source = 0x200;
    {
        int m;
        if (opt_int("com.apple.print.PageToPaperMappingType", "n", &m) == 0) mapping = m;
    }
    scal_t t;
    int rc = scaling_info(&doc, &t, layout_cut_source());
    if (rc == 2000) {
        fputs("ERROR: ipf760pdftopdl: the ticket scales the page but has no jp.co.canon.mcd.OutputPaperNo: Canon's chain gets a "
              "zero document paper and fails in rastertogaro (Page header uses unsupported values)\n", stderr);
        return 1;
    }
    if (rc) {
        fprintf(stderr, "ERROR: ipf760pdftopdl: scaling settings incomplete (%d): %s\n", rc,
                ticket_bool("kExpansionReduction_v2") ? "kFitToType_v2, kMagnification_v2, kRollPaperWidth_v2 or the output paper keys are missing" : "?");
        return 1;
    }
    /* garopdftopdf main @100001f4e */
    if (!(t.enabled || rot != 0 || flip)) goto passthrough;

    paper_t out;
    int out_bleed = 0, doc_special = doc.type == 1 || doc.type == 3 || doc.type == 7;
    double ex_doc = 0, ex_out = 0;
    static const int rollm[4] = IPF_DEF_MARGIN_ROLL;
    if (doc.type == 1) ex_doc = (int)((rollm[0] + rollm[1]) * 72 / 254);
    if (paper_by_id(t.out_id, &out) == 0) {
        out_bleed = out.type == 3 || out.type == 7;
        if (out.type == 1) ex_out = (int)((rollm[0] + rollm[1]) * 72 / 254);
    }
    out_bleed = out_bleed || t.bleed;
    blk_t T;
    execute2_adjust(&t, doc_special, out_bleed, source, &T);

    int fd = cupsTempFd(tmpout, sizeof tmpout);
    if (fd < 0) return 1;
    close(fd);
    const char *only = getenv("IPF760_XFORM_ONLY");
    if (write_pdf(input, only ? only : tmpout, &T, rot, flip, orient, mapping, ex_doc, ex_out) < 0) return 1;
    if (only) return 0;
    {
        /* Options handed on: createNewArgv2 @100006cfb + createNewcupsOption @100007c0a (CONFIRMED, capstone; spec-jobsettings.md
         * 12.4). rect1 = the input PDF's page 1 media box, rect2 = the media box read back from the written PDF (get_pdfrect
         * @100006c79, called @100002323 and @100002636), so the sizes are those CoreGraphics stored in the file. */
        char *nopt = calloc(strlen(argv[5]) + 8192, 1);
        CGRect r1 = pdf_rect(input), r2 = pdf_rect(tmpout);
        int land = orient == 4 || orient == 2, os_out = 0, ek_mode = 0, pde = 0;
        {
            paper_t op;
            if (paper_by_id(t.out_id, &op) == 0) os_out = op.type == 1;   /* @10000229a: getPaperInfo2(scaling +0x1c) type 1 */
        }
        opt_int(PS "kExtrakitOutPutMode", "n", &ek_mode);
        pde_int("PDEIsRotate", &pde);
        int keep = 1;     /* r14b */
        if (!t.enabled) {
            const char *m = cupsGetOption("media", nopts, opts);
            int cm = m && !strncmp(m, "Custom.", 7);
            keep = !cm && (!ticket_bool("kPrintExtrakit") || (unsigned)(ek_mode - 1) > 1 || !(pde & 0x40));
        }
        int eq = CGRectEqualToRect(r1, r2), newmedia = 0;
        char src[256] = "", newm[256] = "";
        if (land) {      /* @100006ec5: origin from rect1, width = height, height = (float) width */
            double w = r2.size.width;
            r2.origin = r1.origin;
            r2.size.width = r2.size.height;
            r2.size.height = (double)(float)w;
        }
        int rot9 = rot == 90 || rot == 270;
        if (!(keep && !land && eq)) {                                  /* @100006e9d..100006eb0 */
            const char *m = cupsGetOption("media", nopts, opts);
            newmedia = 1;                                              /* @100006f66 */
            if (!keep)                                                 /* @100006f18 */
                snprintf(src, sizeof src, "Custom.%fx%f", r2.size.width, r2.size.height);
            else if (!t.enabled && !os_out && (rot9 || flip) && m)     /* @100006ef8..100006f13, @100007016..100007065 */
                snprintf(src, sizeof src, "%s", m);
            /* @100006f82 / @100006fec: no flip, no 90 / 270, scaling off and r14b: the media buffer is not written */
            if (!flip && !rot9 && !t.enabled && keep) newmedia = 0;
        }
        if (newmedia) snprintf(newm, sizeof newm, "Custom.%fx%f", r2.size.width, r2.size.height);
        /* createNewcupsOption: every option in order; with a new media string PageSize is dropped and media replaced;
         * the options set by createNewArgv2 (GARO_SRCMediaSizeName) are appended. number-up / PMBorder handling (N-up) not ported. */
        cups_option_t *o2 = NULL;
        int n2 = cupsParseOptions(argv[5], 0, &o2);
        for (int i = 0; i < nfwd; i++) {
            char *eqs = strchr(fwd[i], '=');
            *eqs = 0;
            n2 = cupsAddOption(fwd[i], eqs + 1, n2, &o2);
            *eqs = '=';
        }
        for (int i = 0; i < n2; i++) {
            if (newmedia && !strcmp(o2[i].name, "PageSize")) continue;
            const char *v = newmedia && !strcmp(o2[i].name, "media") ? newm : o2[i].value;
            if (strchr(v, ' ')) { strcat(nopt, o2[i].name); strcat(nopt, "='"); strcat(nopt, v); strcat(nopt, "' "); }
            else { strcat(nopt, o2[i].name); strcat(nopt, "="); strcat(nopt, v); strcat(nopt, " "); }
        }
        if (newmedia && !cupsGetOption("media", n2, o2)) { strcat(nopt, "media="); strcat(nopt, newm); strcat(nopt, " "); }
        if (src[0]) { strcat(nopt, "jp.co.canon.garo.cups.Settings.GARO_SRCMediaSizeName="); strcat(nopt, src); }
        cupsFreeOptions(n2, o2);
        fprintf(stderr, "DEBUG: ipf760pdftopdl options handed on: %s\n", nopt);
        const char *cg = getenv("IPF760_CGPDFTORASTER") ? getenv("IPF760_CGPDFTORASTER") : "/usr/libexec/cups/filter/cgpdftoraster";
        const char *rf = getenv("IPF760_RASTERFILTER") ? getenv("IPF760_RASTERFILTER")
                                                       : "/Library/Printers/Canon/iPF760Native/Filter/rastertoipf760";
        int p[2];
        if (pipe(p) < 0) return 1;
        pid_t c1 = fork();
        if (c1 == 0) {
            dup2(p[1], 1); close(p[0]); close(p[1]);
            execl(cg, cg, argv[1], argv[2], argv[3], "1", nopt, tmpout, (char *)NULL);
            _exit(127);
        }
        pid_t c2 = fork();
        if (c2 == 0) {
            dup2(p[0], 0); close(p[0]); close(p[1]);
            execl(rf, rf, argv[1], argv[2], argv[3], argv[4], nopt, (char *)NULL);
            _exit(127);
        }
        close(p[0]); close(p[1]);
        int st2 = 0, st1 = 0;
        waitpid(c2, &st2, 0);
        if (!(WIFEXITED(st2) && WEXITSTATUS(st2) == 0)) kill(c1, SIGTERM);
        waitpid(c1, &st1, 0);
        unlink(tmpout);
        if (tmpin[0]) unlink(tmpin);
        return WIFEXITED(st2) ? WEXITSTATUS(st2) : 1;
    }

passthrough:;
    /* No transform: the original PDF goes to cgpdftoraster as it is (garopdftopdf @100002364). */
    {
        const char *cg = getenv("IPF760_CGPDFTORASTER") ? getenv("IPF760_CGPDFTORASTER") : "/usr/libexec/cups/filter/cgpdftoraster";
        const char *rf = getenv("IPF760_RASTERFILTER") ? getenv("IPF760_RASTERFILTER")
                                                       : "/Library/Printers/Canon/iPF760Native/Filter/rastertoipf760";
        if (getenv("IPF760_XFORM_ONLY")) { fputs("DEBUG: ipf760pdftopdl passthrough\n", stderr); return 0; }
        /* the options are untouched (Canon: no createNewcupsOption call); the PPD-derived ticket keys are added, as they
         * would be in the options of Canon's chain */
        char *popt = calloc(strlen(argv[5]) + sizeof fwd + 64, 1);
        strcpy(popt, argv[5]);
        for (int i = 0; i < nfwd; i++) { strcat(popt, " "); strcat(popt, fwd[i]); }
        argv[5] = popt;
        int p[2];
        if (pipe(p) < 0) return 1;
        pid_t c1 = fork();
        if (c1 == 0) {
            dup2(p[1], 1); close(p[0]); close(p[1]);
            execl(cg, cg, argv[1], argv[2], argv[3], "1", argv[5], input, (char *)NULL);
            _exit(127);
        }
        pid_t c2 = fork();
        if (c2 == 0) {
            dup2(p[0], 0); close(p[0]); close(p[1]);
            execl(rf, rf, argv[1], argv[2], argv[3], argv[4], argv[5], (char *)NULL);
            _exit(127);
        }
        close(p[0]); close(p[1]);
        int st2 = 0, st1 = 0;
        waitpid(c2, &st2, 0);
        if (!(WIFEXITED(st2) && WEXITSTATUS(st2) == 0)) kill(c1, SIGTERM);
        waitpid(c1, &st1, 0);
        if (tmpin[0]) unlink(tmpin);
        return WIFEXITED(st2) ? WEXITSTATUS(st2) : 1;
    }
}
