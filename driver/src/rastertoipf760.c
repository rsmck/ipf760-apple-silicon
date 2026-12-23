/*
 * rastertoipf760: CUPS filter for the Canon imagePROGRAF iPF760.
 *
 * Input:  CUPS raster, 8-bit chunky RGB (made by macOS cgpdftoraster from the PPD).
 * Output: CPCA-framed GARO on stdout, for the socket, lpd or usb backend. The bytes follow Canon's own
 *         filter (docs/re/spec-jobsettings.md, spec-cpca.md, spec-colourtables.md, spec-pixelpath.md).
 *
 * Usage (CUPS): rastertoipf760 job user title copies options [file]
 *
 * Data (tools/gen_colour_data.py): $IPF760_DATADIR/tables, default /Library/Printers/Canon/iPF760Native/data.
 * Test switches (-o): ipf-envelope=none (plain GARO), ipf-compress=none (raw rows), ipf-colour=none (no CSC1).
 * Test environment: IPF760_TEST_TIME (epoch seconds) and IPF760_TEST_HOST replace the clock and hostname.
 */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include <cups/cups.h>
#include <cups/ppd.h>
#include <cups/raster.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "cpca.h"
#include "csc1.h"
#include "data.h"
#include "garo.h"
#include "ipf760_tables.h"
#include "layout.h"
#include "settings.h"

#define BAND_ROWS 32          /* Canon getBandHeight */
#define DEFAULT_DATADIR "/Library/Printers/Canon/iPF760Native/data"
#define TICKET "com.apple.print.PrintSettings."

static volatile sig_atomic_t canceled;

static void on_term(int sig)
{
    (void)sig;
    canceled = 1;
}

/* Read a choice from the job options, falling back to the PPD default. */
static const char *choice(ppd_file_t *ppd, int nopts, cups_option_t *opts, const char *key)
{
    const char *v = cupsGetOption(key, nopts, opts);
    if (v)
        return v;
    ppd_choice_t *c = ppd ? ppdFindMarkedChoice(ppd, key) : NULL;
    return c ? c->choice : NULL;
}

/* Canon print-ticket key "com.apple.print.PrintSettings.<name>..n."; -1 when absent. */
static int tkt_int(int nopts, cups_option_t *opts, const char *name)
{
    char key[160];
    snprintf(key, sizeof key, TICKET "%s..n.", name);
    const char *v = cupsGetOption(key, nopts, opts);
    return v && *v ? (int)strtol(v, NULL, 0) : -1;
}

/* Canon print-ticket boolean "com.apple.print.PrintSettings.<name>..b."; -1 when absent. */
static int tkt_bool(int nopts, cups_option_t *opts, const char *name)
{
    char key[160];
    snprintf(key, sizeof key, TICKET "%s..b.", name);
    const char *v = cupsGetOption(key, nopts, opts);
    return v ? !strcasecmp(v, "true") : -1;
}

static const ipf_paper_t *find_paper(const char *name)
{
    name = paper_alias(name);       /* garo_Comm_getPaperInfo @c0105a00 alias table (layout.h) */
    for (size_t i = 0; i < sizeof ipf_papers / sizeof ipf_papers[0]; i++)
        if (!strcmp(ipf_papers[i].ppd_name, name))
            return &ipf_papers[i];
    return NULL;
}

/* Menu value: Canon ticket key, else the index of the PPD choice in `names`; -1 when absent or "Default". */
static int menu_index(ppd_file_t *ppd, int nopts, cups_option_t *opts, const char *key, const char *ppdopt,
                      const char *const *names)
{
    int v = tkt_int(nopts, opts, key);
    const char *c;
    if (v < 0 && (c = choice(ppd, nopts, opts, ppdopt)))
        for (int i = 0; names[i]; i++)
            if (!strcmp(c, names[i]))
                v = i;
    return v;
}

/*
 * PPD options -> print ticket (spec-jobsettings.md). A Canon ticket key in the options wins over the
 * PPD option; a kQuality_v2 key makes the job strict (Canon quits on an unsupported combination).
 */
static int read_ticket(ppd_file_t *ppd, int nopts, cups_option_t *opts, const ipf_data_t *data,
                       const ipf_paper_t *paper, ticket_t *t, int *strict)
{
    const char *v;
    memset(t, -1, sizeof *t);
    t->paper = paper;

    t->medium = tkt_int(nopts, opts, "kMediumID_v2");
    if (t->medium < 0 && (v = choice(ppd, nopts, opts, "MediaType")) && v[0] == 'M')
        t->medium = atoi(v + 1);

    t->optimization = tkt_int(nopts, opts, "kOptimization_v2");
    if (t->optimization < 0 && (v = choice(ppd, nopts, opts, "CNPriority")))
        t->optimization = !strcmp(v, "LineDrawing") ? 2 : !strcmp(v, "Office") ? 1 : 4;

    t->source = tkt_int(nopts, opts, "kPaperSource_v2");
    if (t->source < 0 && (v = choice(ppd, nopts, opts, "CNPaperSource")))
        t->source = !strcmp(v, "Manual") ? 0x80 : 0x200;

    t->paper_cut = tkt_int(nopts, opts, "kPaperCut_v2");
    if (t->paper_cut < 0 && (v = choice(ppd, nopts, opts, "CNCutting")))
        t->paper_cut = !strcmp(v, "Guideline") ? 3 : !strcmp(v, "Off") ? 2 : 1;

    /* Colour mode: PPD CNColorMode choices are named after Canon's dialog entries (kColorType_v2 values). */
    t->color_type = tkt_int(nopts, opts, "kColorType_v2");
    if (t->color_type < 0 && (v = choice(ppd, nopts, opts, "CNColorMode"))) {
        static const struct { const char *name; int type; } modes[] = {
            { "Color", 1 }, { "Monochrome", 3 }, { "ColorCAD", 5 }, { "ColorCADLight", 10 },
            { "MonochromeBitmap", 6 }, { "MonochromeBK", 7 }, { "NoColorCorrection", 11 },
        };
        for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++)
            if (!strcmp(v, modes[i].name))
                t->color_type = modes[i].type;
    }

    t->fit_to_type = tkt_int(nopts, opts, "kFitToType_v2");
    t->expansion_reduction = tkt_bool(nopts, opts, "kExpansionReduction_v2");
    t->roll_width = tkt_int(nopts, opts, "kRollPaperWidth_v2");
    t->ppd_roll_width = 0;
    if ((v = choice(ppd, nopts, opts, "CNRollWidth")) && strcmp(v, "Auto"))
        for (size_t i = 0; i < sizeof ipf_rolls / sizeof ipf_rolls[0]; i++)
            if (!strcmp(ipf_rolls[i].name, v))
                t->ppd_roll_width = ipf_rolls[i].width;

    /* Paper handling: the PPD choice names are the PDE menu tags (PAGETIME_MENU etc., spec-paperhandling.md) */
    t->page_drying = menu_index(ppd, nopts, opts, "kPageDryingTime_v2", "CNPageDrying",
                                (const char *[]){ "Default", "None", "Sec30", "Min1", "Min3", "Min5", "Min10", "Min30", "Min60", NULL });
    t->band_drying = menu_index(ppd, nopts, opts, "kBandDryingTime_v2", "CNBandDrying",
                                (const char *[]){ "Default", "None", "Sec1", "Sec3", "Sec5", "Sec7", "Sec9", NULL });
    t->tip_space = menu_index(ppd, nopts, opts, "kTipSpace_v2", "CNTipSpace",
                              (const char *[]){ "Default", "Mm3", "Mm20", NULL });
    t->cut_speed = menu_index(ppd, nopts, opts, "kPaperCutSpeed_v2", "CNCutSpeed",
                              (const char *[]){ "Default", "Fast", "Standard", "Slow", NULL });
    t->dont_white_skip = tkt_bool(nopts, opts, "kDontWhiteSkip_v2");
    if (t->dont_white_skip < 0 && (v = choice(ppd, nopts, opts, "CNDontWhiteSkip")))
        t->dont_white_skip = !strcmp(v, "True");
    t->centering = tkt_bool(nopts, opts, "kCentering_v2");
    if (t->centering < 0 && (v = choice(ppd, nopts, opts, "CNCentering")))
        t->centering = !strcmp(v, "True");

    /* Colour matching (spec-colourmatching.md): Canon ticket keys, else the PPD options (choice order = key value). */
    t->matching_mode = menu_index(ppd, nopts, opts, "kMatchingMode_v2", "CNMatchingMode",
                                  (const char *[]){ "Driver", "ICC", "ColorSync", "None", NULL });
    t->matching_method = menu_index(ppd, nopts, opts, "MatchingMethod_v2", "CNMatchingMethod",
                                    (const char *[]){ "Auto", "Perceptual", "Saturation", "Colorimetric", NULL });
    t->color_space = tkt_int(nopts, opts, "GARO_ColorSpace_v2");
    t->matching_gamma = tkt_int(nopts, opts, "kMatchingGamma");
    t->printer_profile = cupsGetOption(TICKET "OutputProfileName_v2", nopts, opts);
    t->color_model = 0;
    if ((v = choice(ppd, nopts, opts, "ColorModel")))
        t->color_model = !strcmp(v, "RGB48") ? 1 : !strcmp(v, "Gray") ? 2 : !strcmp(v, "Gray16") ? 3 : 0;

    /* Print options (spec-printoptions.md): Canon ticket keys win over the PPD options. */
    t->one_direction = tkt_bool(nopts, opts, "kForceOneDirection_v2");
    if (t->one_direction < 0 && (v = choice(ppd, nopts, opts, "CNOneDirection")))
        t->one_direction = !strcmp(v, "True");
    t->economy = tkt_bool(nopts, opts, "EconomyPrint");
    if (t->economy < 0 && (v = choice(ppd, nopts, opts, "CNEconomy")))
        t->economy = !strcmp(v, "True");
    t->graze = tkt_bool(nopts, opts, "kGrazeGuard_v2");
    if (t->graze < 0 && (v = choice(ppd, nopts, opts, "CNGrazeGuard")))
        t->graze = !strcmp(v, "True");
    t->sdraft = tkt_bool(nopts, opts, "SDraftPrint");          /* not offered by the iPF760 dialog: ticket only */
    t->ink_impact = tkt_bool(nopts, opts, "kInkImpact");
    t->max_pass = tkt_bool(nopts, opts, "kMaxPass_v2");
    t->highest = tkt_bool(nopts, opts, "HighestQuality");
    t->layout_rows = tkt_int(nopts, opts, "kLayoutRows");
    t->layout_cols = tkt_int(nopts, opts, "kLayoutColumns");
    t->pm_layout_rows = tkt_int(nopts, opts, "PMLayoutRows");

    t->quality = tkt_int(nopts, opts, "kQuality_v2");
    t->resolution = tkt_int(nopts, opts, "kResolutionID_v2");
    *strict = t->quality >= 0;
    if (!*strict && (v = choice(ppd, nopts, opts, "CNQuality"))) {
        int level = !strcmp(v, "Fast") ? 0 : !strcmp(v, "High") ? 2 : !strcmp(v, "Highest") ? 3 : 1;
        int medium = t->medium >= 0 ? t->medium : (paper && paper->borderless ? 1281 : 258);
        int opt = t->optimization >= 0 ? t->optimization : 4;
        if (!ipf_data_find(data, medium, opt, 2, 2, 1) && !ipf_data_find(data, medium, opt, 1, 2, 1) &&
            !ipf_data_find(data, medium, opt, 4, 2, 1) && !ipf_data_find(data, medium, opt, 1, 1, 1)) {
            fprintf(stderr, "WARNING: Print Priority %d not available for media %d, using Image\n", opt, medium);
            t->optimization = opt = 4;
        }
        int pm, res;
        if (settings_quality_level(data, medium, opt, level, &pm, &res) == 0) {
            t->quality = pm;
            t->resolution = res;
        }
    }
    return 0;
}

/* Fill the PJL job settings from the first page header. */
static void job_from_header(garo_job_t *j, const cups_page_header2_t *h, const ipf_outpaper_t *o, int roll)
{
    j->raster_dpi = (int)h->HWResolution[0];
    j->roll = roll;
    /* o = Canon's output paper struct (settings_output_paper): normal and _CUT as in the XML, _OS = size + 2 x 3 mm
     * with 3 mm margins (set_oversize_paper), _BL = size - 2 x 3 mm with -3 mm margins (set_boderless_paper),
     * custom = the page size. Struct order is left, right, top, bottom (J5XX_BeginJob: +0x40 TOP, +0x44 BOTTOM). */
    j->paper_name = o->name;
    j->orient = o->orient;
    j->paper_width = o->width;
    j->paper_length = o->length;
    j->margin_left = o->margin[0];
    j->margin_right = o->margin[1];
    j->margin_top = o->margin[2];
    j->margin_bottom = o->margin[3];
}

/* Colour-table blocks of the job: ESC$b<len>W + payload, in GARO_Command wire order. */
static int build_general(const ipf_data_t *d, const uint16_t *blk, buf_t *out)
{
    for (int k = 0; k < 6; k++) {
        size_t len = 0;
        uint8_t *b = ipf_data_file(d, 'b', blk[k], &len);
        if (!b)
            return -1;
        buf_printf(out, "\x1b$b%zuW", len);
        buf_append(out, b, len);
        free(b);
    }
    return 0;
}

/* _removeWhiteImageLine @100004c34 for RGB (bpp 3 for 8 bit, 6 for 16 bit): pixel-exact span of non-white
 * (0xFF bytes) pixels; 0 = white row. */
static int white_span(const uint8_t *row, uint32_t w, size_t bpp, uint32_t *x0, uint32_t *x1)
{
    size_t n = bpp * (size_t)w, lead = 0, trail = 0;
    while (lead < n && row[lead] == 0xFF)
        lead++;
    if (lead / bpp == w)
        return 0;
    while (trail < n && row[n - 1 - trail] == 0xFF)
        trail++;
    if (trail / bpp == w)
        return 0;
    *x0 = (uint32_t)(lead / bpp);
    *x1 = w - (uint32_t)(trail / bpp);
    return 1;
}

int main(int argc, char *argv[])
{
    if (argc < 6 || argc > 7) {
        fputs("Usage: rastertoipf760 job user title copies options [file]\n", stderr);
        return 1;
    }
    signal(SIGTERM, on_term);

    int fd = 0;
    if (argc == 7 && (fd = open(argv[6], O_RDONLY)) < 0) {
        perror("ERROR: unable to open raster file");
        return 1;
    }

    opts = NULL;
    nopts = cupsParseOptions(argv[5], 0, &opts);
    ppd_file_t *ppd = getenv("PPD") ? ppdOpenFile(getenv("PPD")) : NULL;
    if (ppd) {
        ppdMarkDefaults(ppd);
        cupsMarkOptions(ppd, nopts, opts);
    }
    /* A Free Layout job was handed to the app by ipf760freelayout: print nothing. */
    const char *fl = choice(ppd, nopts, opts, "CNFreeLayout");
    if (fl && !strcasecmp(fl, "True")) {
        fputs("INFO: Job sent to iPF760 Free Layout, nothing printed\n", stderr);
        char sink[65536];
        while (read(fd, sink, sizeof sink) > 0)
            ;
        if (ppd)
            ppdClose(ppd);
        cupsFreeOptions(nopts, opts);
        return 0;
    }

    const char *datadir = getenv("IPF760_DATADIR") ? getenv("IPF760_DATADIR") : DEFAULT_DATADIR;
    ipf_data_t data;
    if (ipf_data_open(&data, datadir) < 0) {
        fprintf(stderr, "ERROR: cannot read the media tables in %s/tables (run make install)\n", datadir);
        return 1;
    }

    cups_raster_t *ras = cupsRasterOpen(fd, CUPS_RASTER_READ);
    cups_page_header2_t h;
    cpca_t cpca;
    cpca_init(&cpca, stdout);
    /* Test switch: -o ipf-envelope=none sends plain GARO without the CPCA envelope. */
    const char *env = cupsGetOption("ipf-envelope", nopts, opts);
    cpca.raw = env && !strcmp(env, "none");
    if (cpca.raw)
        fputs("DEBUG: sending plain GARO, no CPCA envelope\n", stderr);
    const char *colour = cupsGetOption("ipf-colour", nopts, opts);
    int no_colour = colour && !strcmp(colour, "none");
    /* Test switch: -o ipf-mono-layout=canon sends gray bands exactly as Canon's chain does (spec-pixelpath.md
     * section 11.3: rows read with a stride of 1/3 of what was written, shifted left by 2 * x0). */
    const char *ml = cupsGetOption("ipf-mono-layout", nopts, opts);
    int canon_mono = ml && !strcmp(ml, "canon");
    uint8_t *mono_buf = NULL;
    int mono = 0, in16 = 0;

    garo_t garo;
    csc1_t csc1;
    buf_t general = { 0 };
    int have_csc1 = 0, page = 0, status = 0, started = 0;
    uint8_t *src = NULL, *dst = NULL;

    while (!canceled && cupsRasterReadHeader2(ras, &h)) {
        if (h.cupsColorSpace != CUPS_CSPACE_RGB || (h.cupsBitsPerColor != 8 && h.cupsBitsPerColor != 16) ||
            h.cupsColorOrder != CUPS_ORDER_CHUNKED || h.HWResolution[0] != h.HWResolution[1] ||
            h.HWResolution[0] == 0 || 1200 % h.HWResolution[0] != 0) {
            fputs("ERROR: unsupported raster format (need 8- or 16-bit chunky RGB, 150-1200 dpi)\n", stderr);
            status = 1;
            break;
        }

        if (page == 0) {
            /* rastertogaro takes the page from the job OPTIONS, not from the raster header (spec-jobsettings.md section 12):
             * GARO_SRCMediaSizeName, else media, else PageSize; the header name is only the fallback. */
            const char *pname = cupsGetOption("jp.co.canon.garo.cups.Settings.GARO_SRCMediaSizeName", nopts, opts);
            if (!pname) pname = cupsGetOption("media", nopts, opts);
            /* PageSize from Canon's option list: createCommonData @1000017ec..10000181a adds the marked PPD choice of
             * PageSize (and the other _ppd_opt_name entries) before the job options; getOptionValueCString @10000f05a
             * reads that list. So a job without media / PageSize gets the PPD default, not the raster header name. */
            if (!pname) pname = choice(ppd, nopts, opts, "PageSize");
            const ipf_paper_t *paper = find_paper(pname ? pname : h.cupsPageSizeName);
            ticket_t t;
            jobinfo_t ji;
            int strict;
            char err[256];
            read_ticket(ppd, nopts, opts, &data, paper, &t, &strict);
            t.page_pt[0] = h.cupsPageSize[0];
            t.page_pt[1] = h.cupsPageSize[1];
            {
                layout_out_t lo;
                t.out_valid = 0; t.out_entry = NULL;   /* read_ticket memset the struct to -1 */
                if (layout_rtg_output(h.cupsPageSizeName, h.cupsPageSize, &lo) == 0) {
                    t.out_valid = 1;
                    t.out_entry = lo.entry;
                    t.out_pt[0] = lo.w_pt;
                    t.out_pt[1] = lo.h_pt;
                    t.out_bleed = lo.bleed;
                    t.out_cut = lo.cut;
                    t.out_rot = lo.rot;
                }
            }
            /* The same settings as Canon ticket keys, so Canon's filter can be run on the same job for comparison. */
            fprintf(stderr, "DEBUG: ipf760 canon-ticket media=%s kMediumID_v2..n.=%d kQuality_v2..n.=%d "
                    "kResolutionID_v2..n.=%d kOptimization_v2..n.=%d kPaperSource_v2..n.=%d kColorType_v2..n.=%d\n",
                    h.cupsPageSizeName, t.medium, t.quality, t.resolution, t.optimization, t.source, t.color_type);
            /* libcanon_cpca z_InitializeParameters @1a60 resends the data only when the option list holds the exact
             * key CNCopies or com.apple.print.PrintSettings.PMCopies (no ..n. suffix, compared with strcmp in
             * zGetValue @df0) with a value >= 2. Dialog jobs carry neither (PMCopies arrives as ..n.), so Canon's
             * stream is the same for any copy count. The resend stream itself is NOT READ: refuse those keys. */
            const char *cc = cupsGetOption("CNCopies", nopts, opts);
            if (!cc) cc = cupsGetOption(TICKET "PMCopies", nopts, opts);
            if (cc && atoi(cc) >= 2) {
                fputs("ERROR: Canon's copy resend (CNCopies / PMCopies >= 2 in the option list) is not ported\n", stderr);
                status = 1;
                break;
            }
            if (settings_to_jobinfo(&t, &data, &ji, err, sizeof err) < 0) {
                fprintf(stderr, "ERROR: %s\n", err);
                status = 1;
                break;
            }
            in16 = ji.in_bits == 16;
            if ((unsigned)ji.in_bits != h.cupsBitsPerColor) {
                /* rastertogaro takes the depth from ColorModel (_setColorSetting_forGARO @10000c313), not the header */
                fprintf(stderr, "ERROR: ColorModel %s needs a %d-bit raster, got %u-bit\n", in16 ? "RGB48" : "RGB",
                        ji.in_bits, h.cupsBitsPerColor);
                status = 1;
                break;
            }

            garo_job_t job = { 0 };
            job_from_header(&job, &h, &ji.out, (ji.paper_source & IPF_ROLL_SOURCES) != 0);
            job.save_paper = ji.save_paper;
            job.banner = ji.banner;
            job.centered = ji.print_centered;
            mono = ji.mono;
            job.channels = mono ? 1 : 3;
            if (mono && no_colour) {
                fputs("DEBUG: ipf-colour=none ignored for a gray colour mode\n", stderr);
                no_colour = 0;
            }
            const char *cmp = cupsGetOption("ipf-compress", nopts, opts);
            job.uncompressed = cmp && !strcmp(cmp, "none");  /* test switch */
            job.qshift = ji.qshift;
            if (build_general(&data, ji.blk, &general) < 0) {
                fputs("ERROR: colour table file missing (run make install)\n", stderr);
                status = 1;
                break;
            }
            job.general_blocks = general.data;
            job.general_len = general.len;
            if (!no_colour && ji.csc1_file == IPF_CSC1_THROUGH) {
                have_csc1 = csc1_load(&csc1, (const uint8_t *)"t", 1) == 0;
            } else if (!no_colour && ji.csc1_file != 0xFFFF) {
                size_t len = 0;
                uint8_t *c = ipf_data_file(&data, 'c', ji.csc1_file, &len);
                have_csc1 = c && csc1_load(&csc1, c, len) == 0;
                free(c);
                if (!have_csc1) {
                    fputs("ERROR: CSC1 table missing or damaged (run make install)\n", stderr);
                    status = 1;
                    break;
                }
            }
            garo_init(&garo, &job, &cpca.pending);
            started = 1;

            const char *th = getenv("IPF760_TEST_HOST");
            const char *tt = getenv("IPF760_TEST_TIME");
            char host[256] = "";
            if (th)
                snprintf(host, sizeof host, "%s", th);
            else
                gethostname(host, sizeof host - 1);
            cpca_job_t cj = { &ji, argv[3], host, (unsigned)atoi(argv[1]), data.jobgroup,
                              tt ? (time_t)atoll(tt) : time(NULL) };
            if (cpca_prologue(&cpca, &cj) < 0) {
                status = 1;
                break;
            }
            garo_begin_job(&garo);
            cpca_flush(&cpca, 1, 0);   /* Target_StartJob: FlashPdl(partial ok) */
        }
        free(src);
        free(dst);
        free(mono_buf);
        src = malloc((size_t)h.cupsBytesPerLine * BAND_ROWS);
        dst = malloc((size_t)6 * h.cupsWidth * BAND_ROWS);
        mono_buf = malloc((size_t)6 * h.cupsWidth * BAND_ROWS);
        if (!src || !dst || !mono_buf) {
            fputs("ERROR: out of memory\n", stderr);
            status = 1;
            break;
        }
        page++;
        fprintf(stderr, "PAGE: %d 1\n", page);
        fprintf(stderr, "INFO: Printing page %d\n", page);

        /* Canon sends the whole raster in raster coordinates; the printer applies the margins. */
        uint32_t W = h.cupsWidth, H = h.cupsHeight;
        size_t bpp = in16 ? 6 : 3, dstride = bpp * W;
        if (h.cupsBitsPerColor != (in16 ? 16u : 8u)) {
            fputs("ERROR: raster depth changed between pages\n", stderr);
            status = 1;
            goto done;
        }
        garo_begin_page(&garo);
        for (uint32_t y = 0; y < H && !canceled; y += BAND_ROWS) {
            uint32_t n = H - y < BAND_ROWS ? H - y : BAND_ROWS;
            for (uint32_t r = 0; r < n; r++)
                if (cupsRasterReadPixels(ras, src + (size_t)r * h.cupsBytesPerLine, h.cupsBytesPerLine) == 0) {
                    fputs("ERROR: short raster data\n", stderr);
                    status = 1;
                    goto done;
                }
            /* _rasterDataPDL @10000385d: colour-convert each row's non-white span, track the band extent. */
            memset(dst, 0xFF, dstride * n);
            uint32_t lead = 0, trail = 0, minx = W, maxx = 0;
            int leading = 1, nofull = 1;
            for (uint32_t r = 0; r < n; r++) {
                const uint8_t *row = src + (size_t)r * h.cupsBytesPerLine;
                uint32_t x0, x1;
                if (!white_span(row, W, bpp, &x0, &x1)) {
                    if (leading)
                        lead++;
                    trail++;
                    continue;
                }
                if (x0 == 0 && x1 == W)
                    nofull = 0;
                if (have_csc1 && in16) {   /* GAROPR_Convert16In16Out: 6 bytes per pixel at dst + 6 * x0 */
                    if (csc1_convert16(&csc1, (const uint16_t *)(const void *)(row + 6 * x0),
                                       (uint16_t *)(void *)(dst + r * dstride + 6 * x0), x1 - x0) < 0) {
                        fputs("ERROR: 16-bit conversion not available for this colour mode\n", stderr);
                        status = 1;
                        goto done;
                    }
                } else if (have_csc1)   /* GAROPR_Convert8In8Out writes at dst + (bytes per output pixel) * x0 */
                    csc1_convert(&csc1, row + 3 * x0, dst + r * dstride + (size_t)csc1.channels * x0, x1 - x0);
                else
                    memcpy(dst + r * dstride + bpp * x0, row + bpp * x0, bpp * (size_t)(x1 - x0));
                if (x0 < minx) minx = x0;
                if (x1 > maxx) maxx = x1;
                leading = 0;
                trail = 0;
            }
            if ((int)(n - lead - trail) <= 0)
                continue;                                   /* _zSkipNullData: all-white band */
            uint32_t bx0 = 0, bx1 = W;
            if (nofull) {
                if (minx >= maxx)
                    continue;
                bx0 = minx;
                bx1 = maxx;
            }
            uint32_t yb = y + lead, y1 = yb + (n - lead - trail);
            if (y1 > H) y1 = H;
            if (in16) {
                /* Canon (spec-colourmatching.md section 5): _zWhiteSkip_ImageAdjust and _Pdl_RasterData move 6 bytes
                 * per pixel into a tight buffer, ChangeColorFormat_8BITSOUT reads rows of 3 bytes per pixel from it:
                 * wire row k = half k % 2 of raster row k / 2, as 16-bit little-endian sample bytes. */
                size_t w6 = 6 * (size_t)(bx1 - bx0);
                for (uint32_t k = 0; k < y1 - yb; k++)
                    memcpy(mono_buf + k * w6, dst + (size_t)(lead + k) * dstride + 6 * bx0, w6);
                garo_band(&garo, mono_buf, 3 * (size_t)(bx1 - bx0), yb, y1, bx0, bx1 - bx0);
            } else if (!mono) {
                garo_band(&garo, dst + (size_t)lead * dstride + 3 * bx0, dstride, yb, y1, bx0, bx1 - bx0);
            } else if (!canon_mono) {
                /* one gray byte per pixel, each row its own data */
                garo_band(&garo, dst + (size_t)lead * dstride + bx0, dstride, yb, y1, bx0, bx1 - bx0);
            } else {
                /* Canon: pdlwrapper and _Pdl_RasterData move 3 bytes per pixel (PDLLibInputColorSpace RGB),
                 * GARO_Command reads 1 byte per pixel from that tight buffer. */
                size_t w3 = 3 * (size_t)(bx1 - bx0);
                for (uint32_t k = 0; k < y1 - yb; k++)
                    memcpy(mono_buf + k * w3, dst + (size_t)(lead + k) * dstride + 3 * bx0, w3);
                garo_band(&garo, mono_buf, bx1 - bx0, yb, y1, bx0, bx1 - bx0);
            }
            if (cpca_flush(&cpca, 0, 0) < 0) {
                fputs("ERROR: write failed\n", stderr);
                status = 1;
                goto done;
            }
        }
        garo_end_page(&garo);
        cpca_flush(&cpca, 1, 0);
    }

done:
    if (page > 0) {
        garo_end_job(&garo);
        cpca_flush(&cpca, 1, 1);
        cpca_trailer(&cpca);
        fflush(stdout);
    } else if (status == 0) {
        fputs("ERROR: no pages in job\n", stderr);
        status = 1;
    }
    if (started)
        garo_free(&garo);
    if (have_csc1)
        csc1_free(&csc1);
    buf_free(&general);
    ipf_data_close(&data);
    free(src);
    free(dst);
    free(mono_buf);
    cpca_free(&cpca);
    cupsRasterClose(ras);
    if (ppd)
        ppdClose(ppd);
    cupsFreeOptions(nopts, opts);
    if (fd)
        close(fd);
    return canceled ? 0 : status;
}
