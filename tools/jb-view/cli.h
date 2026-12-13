/*
 * jb-view's command line (jb-view.c parses it) and its verbs: png and
 * inspect (inspect.c), sheet (sheet.c), with the images they write
 * (image.c). The verbs work on view.h's core.
 */
#ifndef JB_VIEW_CLI_H
#define JB_VIEW_CLI_H

#include "view.h"

/* Exit statuses (jb-view --help, "Exit status"). */
enum {
    JV_EXIT_OK = 0,
    JV_EXIT_FAIL = 1,     /* an input, output or context failed */
    JV_EXIT_USAGE = 2,    /* the command line */
    JV_EXIT_REFUSED = 3,  /* the library refused calls while drawing */
    JV_EXIT_UNDRAWN = 4   /* inspect --fail-on-undrawn: draws left undrawn */
};

enum { JV_MAX_TEXTURES = 256, JV_MAX_AT = 64, JV_MAX_CELLS = 64 };

typedef struct jv_cli {
    const char *verb;
    const char *input;
    const char *textures[JV_MAX_TEXTURES];
    int texture_count;
    jv_setup setup;
    jv_switches sw;
    jv_scene scene;
    /* png, inspect */
    const char *out, *ids, *buckets;
    /* inspect */
    int json, fail_undrawn, limit;
    int at[JV_MAX_AT][2];
    int at_count;
    /* sheet */
    const char *cells[JV_MAX_CELLS];
    int cell_count;
    const char *rows, *cols;
    int columns, cell_scale;
} jv_cli;

int jv_png(const jv_cli *cli);
int jv_inspect(const jv_cli *cli);
int jv_sheet(const jv_cli *cli);

/* Shared by the verbs. */

/* Reads the files and opens the view; prints why not. 1 or 0. */
int jv_open(const jv_cli *cli, jv_assets *a, jv_view *v, int reserve_widescreen);

/* The first refused call: "jb_draw_mesh: the frame is full ... (out of
   memory)". */
void jv_first_refused(const jb_stats *s, char *out, size_t size);

/* What the frame's statistics say of refused calls, to stderr: 1 when
   there were any. */
int jv_report_refused(const jb_stats *s, const char *where);

/* Prints "jb-view: " and the message to stderr. */
void jv_error(const char *fmt, ...)
#if defined(__MINGW_PRINTF_FORMAT)
    __attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

/* Images (image.c): RGBA, 4 bytes a pixel, rows with no padding. */
typedef struct jv_image {
    int width, height;
    uint8_t *rgba;
} jv_image;

int jv_image_alloc(jv_image *im, int width, int height, uint32_t fill);
void jv_image_free(jv_image *im);
/* src (width x height) into dst at (x, y), clipped to dst. */
void jv_image_blit(jv_image *dst, int x, int y, const uint8_t *src, int width, int height);
/* A frame drawn at scale from into an image at scale to: whole blocks
   averaged where from is a multiple of to, else the nearest pixel (a
   lower scale's pixels repeated). */
int jv_image_rescale(jv_image *out, const uint8_t *src, int width, int height, int from, int to);
/* Debug IDs in false colour: a colour of its own for each draw (from a
   hash of its ID), black for no draw, white for the console level. */
int jv_ids_image(jv_image *out, const jv_capture *cap);
/* Each pixel's bucket: the nearest bucket any draw of the frame is in
   red, through green, to the farthest blue; black for none (no draw, the
   console level or 2D). */
int jv_buckets_image(jv_image *out, const jv_capture *cap);
/* jb_png_write, with a message on failure. 1 or 0. */
int jv_write_png(const char *path, const jv_image *im);

#endif
