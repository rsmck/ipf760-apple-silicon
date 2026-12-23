/*
 * Job settings: print ticket / PPD options -> GARO job-info values, as Canon's rastertogaro
 * createJobInfo does (docs/re/spec-jobsettings.md, reference tools/ref/jobsettings.py).
 */
#ifndef IPF_SETTINGS_H
#define IPF_SETTINGS_H

#include <stdint.h>

#include "data.h"
#include "ipf760_tables.h"

/* Values read from the print ticket. -1 = key absent. */
typedef struct {
    int medium;        /* kMediumID_v2 */
    int quality;       /* kQuality_v2 = GARO_PrintMethod */
    int resolution;    /* kResolutionID_v2 */
    int optimization;  /* kOptimization_v2 (Print Priority) */
    int source;        /* kPaperSource_v2 */
    int paper_cut;     /* kPaperCut_v2 */
    int color_type;    /* kColorType_v2 (print dialog value, 1 = Color) */
    const ipf_paper_t *paper;  /* the `media` page size, or NULL */
    int fit_to_type;           /* kFitToType_v2 (1 = fit to roll width) */
    int expansion_reduction;   /* kExpansionReduction_v2 (bool) */
    int roll_width;            /* kRollPaperWidth_v2, 0.1 mm */
    int ppd_roll_width;        /* PPD CNRollWidth in 0.1 mm, 0 = Auto */
    double page_pt[2];         /* page header cupsPageSize in points (only used for custom sizes) */
    /* paper handling (spec-paperhandling.md); -1 = absent */
    int page_drying;           /* kPageDryingTime_v2, 0..8 */
    int band_drying;           /* kBandDryingTime_v2, 0..6 */
    int tip_space;             /* kTipSpace_v2, 0..2 */
    int cut_speed;             /* kPaperCutSpeed_v2, 0..3 */
    int dont_white_skip;       /* kDontWhiteSkip_v2 (bool): @PJL SAVE_PAPER */
    int centering;             /* kCentering_v2 (bool) */
    /* rastertogaro's output paper (layout.h layout_rtg_output, spec-jobsettings.md section 12); out_valid 0 = not computed:
     * the page `paper` / page_pt are used as the output paper */
    int out_valid;
    const ipf_paper_t *out_entry;  /* getPaperInfo2 of the output paper id, NULL = 0x2742 (custom size) */
    double out_pt[2];          /* output size in points (custom size only) */
    int out_bleed, out_cut, out_rot;   /* scaling +0x0c, getPaperType, GARO_RotatePageValue */
    /* colour matching (spec-colourmatching.md); -1 = absent */
    int matching_mode;         /* kMatchingMode_v2: 0 driver, 1 ICC, 2 ColorSync, 3 no correction */
    int matching_method;       /* MatchingMethod_v2 (GARO_DriverMatchingMethod) */
    int color_space;           /* GARO_ColorSpace_v2 (GARO_MatchingColorSpace: 1 = Adobe RGB) */
    int matching_gamma;        /* kMatchingGamma: 0 = 1.8, 1 = 2.2 */
    int color_model;           /* PPD ColorModel: 0 RGB, 1 RGB48, 2 Gray, 3 Gray16 */
    const char *printer_profile;   /* OutputProfileName_v2 (GARO_PrinterProfileName), NULL = absent */
    /* print options (spec-printoptions.md); booleans -1 = absent */
    int one_direction;         /* kForceOneDirection_v2 */
    int economy, sdraft;       /* EconomyPrint, SDraftPrint */
    int ink_impact, max_pass;  /* kInkImpact, kMaxPass_v2 */
    int highest;               /* HighestQuality */
    int graze;                 /* kGrazeGuard_v2 */
    int layout_rows, layout_cols, pm_layout_rows;   /* kLayoutRows, kLayoutColumns, PMLayoutRows (N-up code only) */
} ticket_t;

/*
 * The output paper Canon's createJobInfo builds (GARO_OutputPaperSizeInfoStruct, 0x70 bytes) from PaperInfoiPF760.xml:
 * getPaperInfo2 + set_oversize_paper @100017f8d / set_boderless_paper @100018068 + the roll limits clamp @100012630.
 * It feeds @PJL PAPER/PAPERWIDTH/PAPERLENGTH/margins and attribute 0x07ED (spec-pipeline.md section 11).
 */
typedef struct {
    const char *name;          /* struct +0x1c, GARO_CmdPaperSizeName */
    int orient;                /* +0x60, GARO_CmdPaperOrient (0 = custom) */
    int cpca_id;               /* +0x04, GARO_CpcaPaperID */
    int type;                  /* +0x64, GARO_PaperSizeType */
    int width, length;         /* +0x30, +0x34, 0.1 mm */
    int margin[4];             /* +0x38..+0x44: left, right, top, bottom, 0.1 mm */
} ipf_outpaper_t;

/* cut_sheet: the paper source is a cut sheet tray (custom sizes then get the cut sheet default margins). */
void settings_output_paper(const ipf_paper_t *p, const double page_pt[2], int cut_sheet, int bleed, int rot, ipf_outpaper_t *o);

typedef struct {
    int medium, quality, resolution, optimization;
    int paper_source;          /* GARO_PaperSource */
    int color_mode;            /* GARO_ColorMode */
    int mono;                  /* 1 output channel (ColorMode 2, 4, 7), else 3 */
    const ipf_row_t *row;      /* media-database row: CPCA ids, output bits, table files */
    int matching_mode;         /* GARO_MatchingMode (1 driver, 3 ColorSync, 4 none; 0 = not read for this ColorMode) */
    int csc1_file;             /* CSC1 table file id, IPF_CSC1_THROUGH (h_through) or 0xFFFF (none) */
    int in_bits;               /* raster bits per colour Canon expects: 8, or 16 for ColorModel RGB48 */
    /* CPCA values (spec-jobsettings.md section 6) */
    int cpca_print_method;     /* 07FA */
    int cpca_cutting;          /* 08A9, -1 = not sent */
    int cpca_tray;             /* 086E */
    int cpca_quality_lv;       /* 0927 */
    int cpca_borderless;       /* 0969 */
    int cpca_roll_width;       /* 096A: GARO_CPCA_RollWidth id, 0xFFFF = none */
    int fullbleed;             /* GARO_FullBleedON: PJL margins are -3 mm, 0969 = 2 */
    /* DetailMedia 0x4006 (spec-paperhandling.md): GARO_CPCA_* values, 2 = Printer Default (not sent) */
    int pages_drying, scans_drying, roll_blank, cut_speed;
    int save_paper;            /* GARO_IsNotPrintSpace: @PJL SET SAVE_PAPER=ON */
    int banner;                /* GARO_IsBanner: @PJL SET BANNER=ON */
    int print_centered;        /* GARO_PrintCentered: ROLLMEDIA_CENTER / CUTMEDIA_CENTER value */
    int medium_size, medium_width, medium_height, medium_orient; /* 07ED */
    ipf_outpaper_t out;        /* output paper: PJL and 07ED */
    /* print options */
    int oneway;                /* GARO_CPCA_ForceOneDirection: 0x0933 byte, 2 = unidirectional, else 1 */
    int path_mode;             /* PDLENV 0x4014 byte (CNG_ExeSetPathMode) */
    int qshift;                /* @PJL SET QSHIFT value 0 / 1, -1 = line not sent */
    int nup;                   /* GARO_CPCA_LayoutNUp: 0x08B5 byte */
    uint16_t blk[6];           /* colour-table block files in wire order (economy / draft sets when selected) */
} jobinfo_t;

/*
 * Returns 0 on success. When Canon's filter would quit (combination not in the media database),
 * returns -1 and writes a message to err.
 */
int settings_to_jobinfo(const ticket_t *t, const ipf_data_t *d, jobinfo_t *ji, char *err, size_t errlen);

#define IPF_CSC1_THROUGH 0x10000   /* csc1_file: the fixed csc1thrh conversion (no table file) */

/*
 * PPD "Print Quality" (generic level 0 Fast, 1 Standard, 2 High, 3 Highest) -> (print method,
 * resolution id) valid for this medium and optimization. Canon's labels differ per medium
 * (spec-jobsettings.md section 4.1); the PPD cannot, so the level is an ordinal mapped here.
 * Returns 0 and sets *pm and *res, or -1 if the medium has no row for opt.
 */
int settings_quality_level(const ipf_data_t *d, int medium, int opt, int level, int *pm, int *res);

/* kColorType_v2 (print dialog) -> GARO_ColorMode, as rastertogaro createJobInfo; -1 (absent) -> 1. */
int settings_color_mode(int color_type);

#endif
