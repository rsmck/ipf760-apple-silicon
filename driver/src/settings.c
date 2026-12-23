#include "settings.h"

#include <stdio.h>
#include <string.h>

/* DefaultSettingsiPF760.xml, with the borderless overrides of validateDefSettings @10001551c. */
enum {
    DEF_MEDIUM = 258, DEF_PRINT_METHOD = 2, DEF_RESOLUTION = 2, DEF_OPTIMIZATION = 4, DEF_QUALITY = 2,
    BL_MEDIUM = 1281, BL_QUALITY = 1, BL_PRINT_METHOD = 1, BL_RESOLUTION = 2,
};

static int tray_alias(int ticket_src, int dict_src)
{
    int src = ticket_src >= 0 ? ticket_src : dict_src;
    if (ticket_src >= 0 && (src == 0 || src == 0xF1))
        return src == 0 ? 0xC9 : 0xD3;
    switch (src) {
    case 1: return 0x0B;
    case 2: return 0x65;
    case 0x10: return 0x14;
    case 0x80: return 0x12;
    case 0x100: return 0xCB;
    case 0x400: return 0xD3;
    case 0x2000: return 0x14;
    default: return 0xC9;
    }
}

static const ipf_media_t *find_medium(int id)
{
    for (size_t i = 0; i < sizeof ipf_media / sizeof ipf_media[0]; i++)
        if (ipf_media[i].id == id)
            return &ipf_media[i];
    return NULL;
}

/*
 * GARO_CPCA_RollWidth (0x096A), createJobInfo @1000141b3..100014848. Width in 0.1 mm, then
 * garo_Comm_getRollWidthID looks it up in GARO_SupportedRollWidth (no match: 0xFFFF):
 *   kFitToType_v2 == 1 and kExpansionReduction_v2: GARO_RollPaperWidth (= kRollPaperWidth_v2, else 0)
 *   else FullBleedON: the output paper width after set_boderless_paper, page width - 2 x 3 mm bleed
 *   else: 0xFFFF without a lookup.
 * A PPD Roll Width on a non-borderless, non-fit page is only used to refuse pages wider than the roll; the id
 * stays 0xFFFF as in Canon's output (A/B on ruler-a2.pdf ISO_A2_OS with kRollPaperWidth_v2=9144, 2026-12-22).
 */
static int roll_width_id(const ticket_t *t, int bl, int fullbleed, int out_width, int *id, char *err, size_t errlen)
{
    const ipf_paper_t *pi = t->paper;
    int width = 0;
    *id = 0xFFFF;
    if (t->fit_to_type == 1 && t->expansion_reduction > 0)
        width = t->roll_width > 0 ? t->roll_width : 0;
    else if (fullbleed)   /* @100014195: [rbp-0x39c] = output struct +0x30, stored @100012758 / @100012932 */
        width = out_width;
    else if (t->ppd_roll_width) {
        if (pi && strcmp(pi->pjl_name, "CUSTOM") && pi->width > t->ppd_roll_width) {
            snprintf(err, errlen, "page %s (%.1f mm wide) is wider than the selected %.1f mm roll", pi->ppd_name,
                     pi->width / 10.0, t->ppd_roll_width / 10.0);
            return -1;
        }
    }
    if (bl && t->ppd_roll_width && t->ppd_roll_width != pi->width + 2 * IPF_FULL_BLEED_MARGIN) {
        snprintf(err, errlen, "borderless page %s needs a %.1f mm roll, but Roll Width is set to %.1f mm", pi->ppd_name,
                 (pi->width + 2 * IPF_FULL_BLEED_MARGIN) / 10.0, t->ppd_roll_width / 10.0);
        return -1;
    }
    for (size_t i = 0; width && i < sizeof ipf_rolls / sizeof ipf_rolls[0]; i++)
        if (ipf_rolls[i].width == width)
            *id = ipf_rolls[i].id;
    return 0;
}

/*
 * What Canon's print dialog (imagePROGRAFPDE) offers for borderless; rastertogaro itself checks none of it and
 * the printer rejects the rest, so these are refused here (spec-jobsettings.md section 10).
 */
static int check_borderless(const ticket_t *t, int medium, int source, char *err, size_t errlen)
{
    const ipf_paper_t *pi = t->paper;
    const ipf_media_t *m = find_medium(medium);
    if (!pi->full_bleed_ok)
        snprintf(err, errlen, "borderless page size %s is not offered for the iPF760 (FullBleedSupportTable.xml)", pi->ppd_name);
    else if (m && !m->borderless)
        snprintf(err, errlen, "medium %d (%s) does not support borderless printing; use e.g. 1281, 1284 or a photo paper",
                 medium, m->name);
    else if (!(source & pi->sources))
        snprintf(err, errlen, "borderless page size %s prints from roll paper only (paper source 0x%x)", pi->ppd_name, source);
    else
        return 0;
    return -1;
}

/*
 * Colour matching -> CSC1 table (docs/re/spec-colourmatching.md, reference tools/ref/colourmatching.py).
 * rastertogaro createJobInfo @10001073b: kMatchingMode_v2 0..3 -> GARO_MatchingMode 1..4 (else 1);
 * MatchingMethod_v2 0..5 -> GARO_DriverMatchingMethod (else 1, absent: the XML default 1);
 * GARO_ColorSpace_v2 1 -> GARO_MatchingColorSpace 1 (else 0); kMatchingGamma -> GARO_DGamma (table @100019090).
 * GARO_Color GARO_Color_CREATE_CSC1 @4a10 (jump tables @5840/@5874) picks the CSC1 sub-table; one that the
 * medium's CSF item lacks makes Canon's filter quit with no output (sweep: every Adobe RGB, method 4/5 job).
 */
static int colour_matching(const ticket_t *t, jobinfo_t *ji, char *err, size_t errlen)
{
    int cm = ji->color_mode;
    ji->in_bits = t->color_model == 1 ? 16 : 8;   /* _setColorSetting_forGARO @10000c313 */
    if (t->color_model == 2 || t->color_model == 3) {
        snprintf(err, errlen, "ColorModel %s (gray raster input, PDLLibInputColorSpace 2/3) is not ported",
                 t->color_model == 2 ? "Gray" : "Gray16");
        return -1;
    }
    ji->csc1_file = ji->row->csc1;
    if (ji->in_bits == 16 && ji->mono) {
        snprintf(err, errlen, "ColorModel RGB48 with a gray colour mode (16-bit gray CSC1) is not ported");
        return -1;
    }
    if (cm != 1)
        return 0;                                  /* MatchingMode is read only for ColorMode 1 and 8 (@40f4) */
    int mm = t->matching_mode;
    mm = mm == 0 ? 1 : mm == 1 ? 2 : mm == 2 ? 3 : mm == 3 ? 4 : 1;
    ji->matching_mode = mm;
    if (mm == 2) {
        /* Kyuanos type 1 (@100010e29): KyuanosInitialize needs /Library/Printers/Canon/GARO/CMMs/ColorGearCMMC.cmm
         * and the GARO/Data files, which Canon's installer does not ship; Canon's filter then sends every converted
         * pixel as CSC1(0,0,0) (garo_Kyuanos_Color_ConvertInToOutColor @9840, sweep icc-*). */
        snprintf(err, errlen, "ICC Matching Mode needs Canon's Kyuanos CMM, which is not installed and not ported "
                 "(Canon's own driver prints the image areas black); use Driver Matching or ColorSync");
        return -1;
    }
    if (mm == 4) {
        ji->csc1_file = IPF_CSC1_THROUGH;          /* h_through */
        return 0;
    }
    if (mm == 3) {
        /* +0x154 (@140a..14b6): GARO_PrinterProfileName is Canon sRGB -> h_srgb_col, else h_through */
        int srgb = t->printer_profile && (!strcmp(t->printer_profile, "sRGB v3.0 (Canon)") ||
                                          !strcmp(t->printer_profile, "sRGB v1.20 (Canon)"));
        ji->csc1_file = srgb ? ji->row->csc1_col : IPF_CSC1_THROUGH;
        if (ji->csc1_file == 0xFFFF) {
            snprintf(err, errlen, "no h_srgb_col table for medium %d (Canon's filter quits)", ji->medium);
            return -1;
        }
        return 0;
    }
    int gamma = t->matching_gamma < 0 ? 1 : t->matching_gamma;
    if (gamma != 1) {
        /* GARO_DGamma != 2.2 sets the adjust flag (GARO_Color_GetValue @4178..41f5): hbc2_xform_preproc */
        snprintf(err, errlen, "Matching gamma %s needs Canon's colour adjustment (hbc2_xform_preproc), which is not ported",
                 gamma == 0 ? "1.8" : "(out of range)");
        return -1;
    }
    int dmm = t->matching_method < 0 ? 1 : t->matching_method > 5 ? 1 : t->matching_method;
    if (t->color_space == 1) {
        snprintf(err, errlen, "Adobe RGB driver matching (h_argb_*) has no table in the media database; Canon's filter quits");
        return -1;
    }
    if (dmm == 4 || dmm == 5) {
        snprintf(err, errlen, "matching method %s (h_srgb_%s) has no table in the media database; Canon's filter quits",
                 dmm == 4 ? "Perceptual (People, Dark Areas)" : "Monitor Matching", dmm == 4 ? "labo" : "mon_d50/d65");
        return -1;
    }
    /* 0 Auto: image objects get h_srgb_per (RenderingType 1 converts everything as POIT); 1 perceptual */
    ji->csc1_file = dmm == 2 ? ji->row->csc1_sat : dmm == 3 ? ji->row->csc1_col : ji->row->csc1;
    if (ji->csc1_file == 0xFFFF && dmm >= 2) {
        snprintf(err, errlen, "matching method %d has no CSC1 table for medium %d (Canon's filter quits)", dmm, ji->medium);
        return -1;
    }
    return 0;
}

/*
 * Print options (docs/re/spec-printoptions.md, reference tools/ref/printoptions.py).
 * rastertogaro createJobInfo: GARO_CPCA_ForceOneDirection = 2 if kForceOneDirection_v2 else 1 (@100014d0a);
 * GARO_CPCA_MaxPass / EconomyPrint 2 / SDraftPrint 4 / InkImpactPrint 8 -> CNG_ExeSetPathMode, where CPCASettings
 * (@10000ad7a..b008) adds them in that order and option_list_add replaces: the last non-zero one wins; a
 * HighestQuality job whose final Optimization is 2 gets 8 when MaxPass is off; none -> 0.
 * GARO_Color (@7920, @7cd0, @8010, @8380): Economy alone selects the *_eprn tables, SDraft alone x_sdraft, both
 * or neither the plain ones (ipf_data_variant; no variant = sub-table missing = Canon quits).
 * @PJL SET QSHIFT (GARO_Command J5XX_Initialize @3077, J5XX_BeginJob @450f): only when media-DB member 0x10 == 0x100,
 * value "1" with kGrazeGuard_v2 else "0". The PDE refuses Economy outside its hint rule (validate @3353..33a0).
 * N-up: GARO_CPCA_LayoutNUp (table @100019120): the 0x08B5 byte only; the pages are not composed here.
 */
static int print_options(const ticket_t *t, const ipf_data_t *d, int opt, jobinfo_t *ji, char *err, size_t errlen)
{
    static const int nup_table[16] = { 2, 3, 2, 4, 2, 9, 2, 5, 6, 2, 2, 2, 2, 2, 2, 7 };
    int eco = t->economy > 0, draft = t->sdraft > 0;
    ji->oneway = t->one_direction > 0 ? 2 : 1;
    int v = 0;
    if (t->max_pass > 0)
        v = 1;
    else if (t->highest > 0 && opt == 2)
        v = 8;
    if (eco) v = 2;
    if (draft) v = 4;
    if (t->ink_impact > 0) v = 8;
    ji->path_mode = v;
    ji->qshift = ji->row->qshift == 0x100 ? (t->graze > 0 ? 1 : 0) : -1;
    int rows = t->layout_rows > 0 ? t->layout_rows : t->pm_layout_rows > 0 ? t->pm_layout_rows : 1;
    int cols = t->layout_cols > 0 ? t->layout_cols : 1;
    ji->nup = rows * cols >= 1 && rows * cols <= 16 ? nup_table[rows * cols - 1] : 2;
    memcpy(ji->blk, ji->row->blk, sizeof ji->blk);
    if (eco && !(ji->row->hint & 0x100) && !(ji->row->hint & 0x800) && !(ji->row->hint & 0x4000)) {
        snprintf(err, errlen, "Economy Printing is not offered for medium %d, print priority %d, print method %d, resolution id %d "
                 "(Canon's print dialog turns it off, validate.framework @3353)", ji->medium, ji->optimization, ji->quality, ji->resolution);
        return -1;
    }
    if (eco != draft) {
        const ipf_variant_t *var = ipf_data_variant(d, ji->row, eco ? 1 : 2);
        if (!var) {
            snprintf(err, errlen, "%s tables do not exist for medium %d, print priority %d, print method %d, resolution id %d, "
                     "colour mode %d in the media database (Canon's filter quits)", eco ? "Economy (x_*_eprn)" : "High-speed (x_sdraft)",
                     ji->medium, ji->optimization, ji->quality, ji->resolution, ji->color_mode);
            return -1;
        }
        memcpy(ji->blk, var->blk, sizeof ji->blk);
    }
    return 0;
}

int settings_to_jobinfo(const ticket_t *t, const ipf_data_t *d, jobinfo_t *ji, char *err, size_t errlen)
{
    const ipf_paper_t *pi = t->paper;
    int bl = pi && pi->borderless;
    int medium = bl ? BL_MEDIUM : DEF_MEDIUM, pm = bl ? BL_PRINT_METHOD : DEF_PRINT_METHOD;
    int res = bl ? BL_RESOLUTION : DEF_RESOLUTION, quality = bl ? BL_QUALITY : DEF_QUALITY;
    int source = 0x200, cutting_type = 4, opt = DEF_OPTIMIZATION;
    if (pi && (pi->sources == 0x10 || pi->sources == 0x2000 || pi->sources == 0x80))
        source = 0x80;                                    /* _CUT sizes */

    if (t->medium >= 0) medium = t->medium;
    if (t->source >= 0) source = t->source == 0 ? 0x200 : t->source == 0xF1 ? 0x400 : t->source;
    if (t->quality >= 0) pm = t->quality;
    if (t->resolution >= 0) res = t->resolution;
    if (t->optimization >= 0) opt = t->optimization;
    if (t->paper_cut >= 0) cutting_type = t->paper_cut == 3 ? 3 : t->paper_cut == 2 ? 1 : 4;

    /* setOptimization @100015b67: HighestQuality with print method 4 turns Optimization 2 or 4 into 1 (@100015c49) */
    if (t->highest > 0 && pm == 4 && (opt == 2 || opt == 4))
        opt = 1;

    if (bl && check_borderless(t, medium, source, err, errlen) < 0)
        return -1;

    memset(ji, 0, sizeof *ji);
    ji->medium = medium;
    ji->quality = pm;
    ji->resolution = res;
    ji->optimization = opt;
    ji->paper_source = source;
    ji->color_mode = settings_color_mode(t->color_type);
    ji->mono = ji->color_mode == 2 || ji->color_mode == 4 || ji->color_mode == 7;
    if (!ipf_data_find(d, medium, opt, pm, res, 1)) {
        snprintf(err, errlen, "medium %d optimization %d print method %d resolution id %d is not supported by the media database",
                 medium, opt, pm, res);
        return -1;
    }
    /* GARO_Color_CREATE_CSC1 fails when the medium has no CSC1 table for the colour mode; Canon quits. */
    ji->row = ipf_data_find(d, medium, opt, pm, res, ji->color_mode);
    if (!ji->row) {
        snprintf(err, errlen, "colour mode %d (kColorType_v2 %d) is not supported for medium %d print method %d resolution id %d",
                 ji->color_mode, t->color_type, medium, pm, res);
        return -1;
    }
    if (colour_matching(t, ji, err, errlen) < 0)
        return -1;
    if (print_options(t, d, opt, ji, err, errlen) < 0)
        return -1;

    int q = t->quality >= 0 ? t->quality : quality;
    ji->cpca_print_method = q == 4 ? 3 : q == 1 ? 1 : 2;

    ji->cpca_cutting = -1;
    if (t->source >= 0) {
        int s2 = t->source == 0 || t->source == 0xF1 ? 0x200 : t->source;
        if (s2 == 0x100 || s2 == 0x200 || s2 == 0x400 || s2 == 0x800) {   /* roll sources only */
            if (t->paper_cut >= 0)
                ji->cpca_cutting = t->paper_cut == 3 ? 3 : t->paper_cut == 2 ? 1 : 4;
            else
                ji->cpca_cutting = cutting_type >= 1 && cutting_type <= 3 ? cutting_type : 4;
        }
    }
    ji->cpca_tray = tray_alias(t->source, source);
    /* Output paper (PJL) and 0x07ED: createJobInfo @100012384..100012775 and @100014848..100014b2c. */
    if (t->out_valid) {
        const double pt2[2] = { t->out_pt[0], t->out_pt[1] };
        settings_output_paper(t->out_entry, pt2, t->out_cut, t->out_bleed, t->out_rot, &ji->out);
    } else
        settings_output_paper(pi, t->page_pt, !(source & IPF_ROLL_SOURCES), 0, 0, &ji->out);
    /* GARO_FullBleedON = (PaperSizeType | 4) == 7 of the OUTPUT paper struct (createJobInfo @100012bc3: the type is
     * output struct +0x64, stored @10001275d) */
    ji->fullbleed = (ji->out.type | 4) == 7;
    ji->cpca_borderless = ji->fullbleed ? 2 : 3;
    if (roll_width_id(t, bl, ji->fullbleed, ji->out.width, &ji->cpca_roll_width, err, errlen) < 0)
        return -1;
    ji->cpca_quality_lv = opt == 1 ? 1 : opt == 2 ? 3 : 2;

    /* Paper handling, createJobInfo @100014d79..10001504d (tables @100019160/190/0b0; spec-paperhandling.md). */
    {
        static const int page_t[9] = { 2, 3, 33, 4, 34, 6, 7, 8, 9 }, band_t[7] = { 2, 3, 10, 11, 12, 13, 14 };
        static const int speed_t[4] = { 2, 32, 21, 27 };
        ji->pages_drying = t->page_drying >= 0 && t->page_drying <= 8 ? page_t[t->page_drying] : 2;
        ji->scans_drying = t->band_drying >= 0 && t->band_drying <= 6 ? band_t[t->band_drying] : 2;
        ji->cut_speed = t->cut_speed >= 0 && t->cut_speed <= 3 ? speed_t[t->cut_speed] : 2;
        /* kTipSpace_v2: 2 -> 0x11 (20 mm), 1 -> 0x23 (GARO_RollMediaBlankValue 30 = 3 mm), else 2 */
        ji->roll_blank = t->tip_space == 2 ? 0x11 : t->tip_space == 1 ? 0x23 : 2;
        ji->save_paper = t->dont_white_skip > 0;
        /* GARO_IsBanner = ticket kPaperSource_v2 in {0, 0xF1} when the key is present (createJobInfo
         * @1000104d1..10001053f); GARO_Command @4728 writes it as @PJL SET BANNER (spec-printoptions.md section 2) */
        ji->banner = t->source == 0 || t->source == 0xF1;
        /* kCentering_v2 @100011e21: from the ticket's kPaperSource_v2 (absent = 0): roll 3, cut sheet/cassette 4 */
        int s = t->source < 0 ? 0 : t->source;
        ji->print_centered = t->centering <= 0 ? 0 :
            (s == 0 || s == 0xF1 || s == 0x100 || s == 0x200 || s == 0x400 || s == 0x800) ? 3 :
            (s == 1 || s == 2 || s == 4 || s == 8 || s == 0x10 || s == 0x80 || s == 0x2000) ? 4 : 0;
        if (bl && (t->centering > 0 || t->paper_cut == 3)) {
            /* PDE: PageOptionPDE clears kCentering_v2 for borderless (STEXT_CENTERING_ALERT), PaperDetail disables
             * the Print Cut Guideline item (makeAutoCutMenu @2c597). rastertogaro itself accepts both. */
            snprintf(err, errlen, "%s cannot be used with borderless printing (Canon's print dialog disables it)",
                     t->centering > 0 ? "Print Centered" : "Print Cut Guideline");
            return -1;
        }
    }

    ji->medium_size = ji->out.cpca_id;
    ji->medium_orient = ji->out.orient ? ji->out.orient : 3;
    if (ji->out.cpca_id == 0x13) {
        /* Custom size id: width and height of the output paper. Without kPrintExtrakit both only get the roll
         * minimum length as lower bound (@100014a80 compares the width with GARO_RollPaperMinLength too). */
        ji->medium_width = ji->out.width < IPF_ROLL_MIN_LENGTH ? IPF_ROLL_MIN_LENGTH : ji->out.width;
        ji->medium_height = ji->out.length < IPF_ROLL_MIN_LENGTH ? IPF_ROLL_MIN_LENGTH : ji->out.length;
    }
    return 0;
}

void settings_output_paper(const ipf_paper_t *p, const double page_pt[2], int cut_sheet, int bleed, int rot, ipf_outpaper_t *o)
{
    static const int roll_margin[4] = IPF_DEF_MARGIN_ROLL, cut_margin[4] = IPF_DEF_MARGIN_CUT;
    memset(o, 0, sizeof *o);
    if (p) {
        o->name = p->pjl_name; o->orient = p->orient; o->cpca_id = p->cpca_paper_id; o->type = p->type;
        o->width = p->width; o->length = p->length;
        memcpy(o->margin, p->margin, sizeof o->margin);   /* XML order: left, right, top, bottom */
        /* @1000123d6..100012485: rotation 90 / 270 or a type 7 paper swaps orientation 1 <-> 2 and width <-> length
         * (and the inch pair); the margins stay. This happens before the _BL / _OS adjustment below. */
        if (rot == 90 || rot == 270 || p->type == 7) {
            if (o->orient == 1) o->orient = 2; else if (o->orient == 2) o->orient = 1;
            int w = o->width; o->width = o->length; o->length = w;
        }
        if (p->borderless) {
            /* set_boderless_paper: getFullBleedMargin (-3 mm) on every side, added to the size */
            for (int i = 0; i < 4; i++) o->margin[i] = IPF_FULL_BLEED_MARGIN;
        } else if (p->type == 1) {
            /* set_oversize_paper: the _OS entry (CUSTOM, id 0x13, margins 0) gets getRollPaperDefMargin, added to the size */
            memcpy(o->margin, roll_margin, sizeof o->margin);
        }
        if (p->borderless || p->type == 1) {
            o->width += o->margin[0] + o->margin[1];
            o->length += o->margin[2] + o->margin[3];
        }
    } else {
        /* Custom size: getPaperInfo2 returns 0x2742 with the struct GARO_CUPS fills (id 0x13, CUSTOM, orient 0, type 4,
         * @c0105ea6); size from the page in points, truncated (@1000125c8..1000125f0); margins by paper source. */
        o->name = "CUSTOM"; o->cpca_id = 0x13; o->type = 4;
        memcpy(o->margin, cut_sheet ? cut_margin : roll_margin, sizeof o->margin);
        if (bleed) {   /* @100012413..1000124ed: scaling struct +0x0c: type 3 and the full bleed margins (-3 mm) */
            o->type = 3;
            for (int i = 0; i < 4; i++) o->margin[i] = IPF_FULL_BLEED_MARGIN;
        }
        o->width = (int)(page_pt[0] * 254.0 / 72.0);
        o->length = (int)(page_pt[1] * 254.0 / 72.0);
    }
    /* @100012630..100012724, kPrintExtrakit false: clamp to the roll limits */
    if (o->width > IPF_ROLL_MAX_WIDTH) o->width = IPF_ROLL_MAX_WIDTH;
    if (o->length > IPF_ROLL_MAX_LENGTH) o->length = IPF_ROLL_MAX_LENGTH;
    if (o->width < IPF_ROLL_MIN_WIDTH) o->width = IPF_ROLL_MIN_WIDTH;
    if (o->length < IPF_ROLL_MIN_LENGTH) o->length = IPF_ROLL_MIN_LENGTH;
}

int settings_color_mode(int color_type)
{
    /* rastertogaro createJobInfo switch @1000105fd: kColorType_v2 -> GARO_ColorMode; absent or other -> 1 */
    switch (color_type) {
    case 2: return 5;   /* Monochrome (Photo) */
    case 3: return 2;   /* Monochrome */
    case 4: return 3;   /* Solid Color */
    case 5: return 6;   /* Color (CAD) */
    case 6: return 4;   /* Monochrome Bitmap */
    case 7: return 7;   /* Monochrome (BK ink) */
    case 9: return 8;   /* Color (Economy) */
    case 10: return 9;  /* Color (CAD) Light */
    case 11: return 10; /* No color correction */
    default: return 1;
    }
}

int settings_quality_level(const ipf_data_t *d, int medium, int opt, int level, int *pm, int *res)
{
    static const int want_pm[4] = { 1, 2, 4, 4 };
    static const int cand_res[4][3] = { { 1, 2, 0 }, { 2, 0, 0 }, { 2, 0, 0 }, { 4, 2, 0 } };
    static const int pm_order[3][3] = { { 1, 2, 4 }, { 2, 1, 4 }, { 4, 2, 1 } };
    static const int any_res[4] = { 2, 1, 4, 8 };
    int w = level < 0 ? 1 : level > 3 ? 3 : level;
    int wi = want_pm[w] == 1 ? 0 : want_pm[w] == 2 ? 1 : 2;

    for (int c = 0; c < 3 && cand_res[w][c]; c++)
        if (ipf_data_find(d, medium, opt, want_pm[w], cand_res[w][c], 1)) {
            *pm = want_pm[w];
            *res = cand_res[w][c];
            return 0;
        }
    for (int i = 0; i < 3; i++)           /* nearest valid print method */
        for (int j = 0; j < 4; j++)
            if (ipf_data_find(d, medium, opt, pm_order[wi][i], any_res[j], 1)) {
                *pm = pm_order[wi][i];
                *res = any_res[j];
                return 0;
            }
    return -1;
}
