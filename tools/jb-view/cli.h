/*
 * jb-view's command line (jb-view.c parses it) and its verbs: png and
 * inspect (inspect.c), sheet (sheet.c), with the images they write
 * (image.c). The verbs work on view.h's core.
 */
#ifndef JB_VIEW_CLI_H
#define JB_VIEW_CLI_H

#include <stdio.h>

#include "view.h"

/* Exit statuses (jb-view --help, "Exit status"). */
enum {
    JV_EXIT_OK = 0,
    JV_EXIT_FAIL = 1,     /* an input, output or context failed */
    JV_EXIT_USAGE = 2,    /* the command line */
    JV_EXIT_REFUSED = 3,  /* the library refused calls while drawing */
    JV_EXIT_UNDRAWN = 4,  /* inspect --fail-on-undrawn: draws left undrawn */
    JV_EXIT_STRICT = 5    /* --strict: a checker slot, or nothing drawn */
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
    int backend_given;  /* --backend, as given (-1 none) */
    int strict;
    /* png, inspect */
    const char *out, *ids, *buckets;
    /* inspect */
    int json, fail_undrawn, limit;
    int at[JV_MAX_AT][2];
    int at_count;
    /* png, inspect, show: how the frame is drawn (--only-face, --opaque,
       --unblend-face) */
    jv_draw draw;
    /* sheet */
    const char *cells[JV_MAX_CELLS];
    int cell_count;
    const char *rows, *cols;
    int columns, cell_scale;
    /* show (its --at is at[0]) */
    int self_test, window_test, frames;
    int window_w, window_h;
    const char *keys, *screenshot;
} jv_cli;

int jv_png(const jv_cli *cli);
int jv_inspect(const jv_cli *cli);
int jv_sheet(const jv_cli *cli);
/* show.c: the window (built with JB_VIEW_WINDOW; without it jb-view.c's
   says so and fails); show_test.c: --self-test, the viewer's state
   (ui.h) driven without a window. */
int jv_show(const jv_cli *cli);
int jv_show_self_test(const jv_cli *cli);

/* The command line (jb-view.c): JV_EXIT_OK with cli filled in and *verb
   the verb (1 png, 2 sheet, 4 inspect, 8 show), -1 when it asked for help
   (printed), or the status to exit with (the message on stderr). cli
   points into argv. show --self-test reads back the commands it gives. */
int jv_parse(int argc, char **argv, jv_cli *cli, int *verb);

/* The --only-face, --opaque and --unblend-face asked for, against the
   mesh loaded (a texture ignores them): 1, or 0 with a message. */
int jv_draw_ok(const jv_cli *cli, const jv_view *v);

/* Shared by the verbs. */

/* Reads the files, opens the view and checks the camera; prints why not.
   JV_EXIT_OK, or the status to exit with (nothing left open). */
int jv_open(const jv_cli *cli, jv_assets *a, jv_view *v, int reserve_widescreen);

/* The pixels of a frame that are not the clear colour (as jb_frame shows
   it) or carry a draw's ID: what --strict calls drawn. */
unsigned long jv_visible_pixels(const jv_cli *cli, const jv_capture *cap);
/* The pixels whose colour is not the clear colour, IDs aside. */
unsigned long jv_coloured_pixels(const jv_cli *cli, const jv_capture *cap);

/* platform.c: stdout set up (binary on Windows, SIGPIPE ignored where
   there is one); and whether two output paths name one file. */
void jv_platform_init(void);
int jv_same_file(const char *a, const char *b);
/* Whether something is at path: a file, a directory, or a symbolic link
   (even one to nothing). */
int jv_path_taken(const char *path);
/* A file made at path for writing (binary), only where nothing is there
   (POSIX open with O_CREAT | O_EXCL; on Windows _O_EXCL), so that two
   programs never both take one name: the file, or NULL with *taken 1 when
   something was there already (0 for another failure). */
FILE *jv_create_new(const char *path, int *taken);

/* --strict: 1, with each reason on stderr (after where, when not NULL),
   when a texture slot was given the checker or nothing was drawn. */
int jv_strict_fails(const jv_cli *cli, const jv_view *v, const jv_capture *cap, const char *where);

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

/* JSON (json.c): the values inspect --json writes, and show with a saved
   view, each on one line (stats: its groups after sep, ", " or a line
   break and indent). Strings as inspect --help says: valid UTF-8 as it is,
   other bytes and control characters as \\u00XX; NULL is null. */
void jv_json_str(FILE *f, const char *s);
/* Whether s is valid UTF-8 throughout (as jv_json_str keeps it). */
int jv_utf8_valid(const char *s);
const char *jv_json_bool(int on);
void jv_json_input(FILE *f, const jv_view *v, const char *path, int palette);
void jv_json_settings(FILE *f, const jv_view *v, uint32_t clear);
void jv_json_probes(FILE *f, const jv_view *v, const jv_draw *d);
void jv_json_camera(FILE *f, const jv_camera *cam);
void jv_json_stats(FILE *f, const jb_stats *s, const char *sep);
void jv_json_pixels(FILE *f, unsigned long total, unsigned long none, unsigned long console,
                    unsigned long other, unsigned long visible);
/* A draw: pixels showing its ID, and those with its blending off (probe;
   -1 not probed, null for a blended face showing none; -2 no probe applies,
   as under --opaque: nothing). */
void jv_json_draw(FILE *f, const jv_view *v, const jv_capture *cap, uint32_t id,
                  unsigned long pixels, long probe);
/* inspect's "at" for the pixel (x, y): pixels[id] counts as jv_capture_pixels
   gives them, probe[id] (or NULL) as jv_json_draw takes. */
void jv_json_at(FILE *f, const jv_view *v, const jv_capture *cap, int x, int y,
                const unsigned long *pixels, const long *probe);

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
/* The first-bucket map: each pixel coloured by the bucket of the draw
   whose ID it holds (jb_debug_draw.bucket: a face's first polygon's), from
   the frame's nearest used bucket red, through green, to its farthest
   blue (jb_stats.bucket_nearest .. bucket_farthest); a draw whose polygons
   went into several buckets (JB_DEBUG_BUCKETS) hatched, its colour and
   white in 2 x 2 checks; black where no 3D draw's ID is. */
int jv_buckets_image(jv_image *out, const jv_capture *cap);
/* jb_png_write, with a message on failure. 1 or 0. */
int jv_write_png(const char *path, const jv_image *im);

#endif
