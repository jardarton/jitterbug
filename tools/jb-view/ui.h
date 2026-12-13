/*
 * jb-view show's state, without a window: what the viewer asks of the core
 * (view.h) and what it shows. A window (show.c) turns its keys, clicks and
 * drags into calls here, draws what jv_ui holds and changes its fields
 * from its panel; show --self-test (show_test.c) makes the same calls with
 * no window at all.
 *
 * The fields under "asked for" are what the user wants; jv_ui_update makes
 * the view so (a switch on the live context, a new context for a new
 * backend) and draws a frame only when something drawn has changed. A
 * change the library refuses is put back, and message says why.
 */
#ifndef JB_VIEW_UI_H
#define JB_VIEW_UI_H

#include <stdio.h>

#include "cli.h"

/* What the frame shows. */
enum { JV_SHOW_COLOUR = 0, JV_SHOW_IDS = 1, JV_SHOW_BUCKETS = 2 };

/* Keys: a character is itself ('d', '2', '['); the others are these. */
enum {
    JV_KEY_LEFT = 0x110000,
    JV_KEY_RIGHT,
    JV_KEY_UP,
    JV_KEY_DOWN,
    JV_KEY_PAGE_UP,
    JV_KEY_PAGE_DOWN,
    JV_KEY_TAB,
    JV_KEY_ESCAPE,
    JV_KEY_F1,
    JV_KEY_SAVE /* Ctrl+S */
};
enum { JV_MOD_SHIFT = 1 };

/* What a drag does: the left button orbits, the right or middle pans. */
enum { JV_DRAG_ORBIT = 0, JV_DRAG_PAN = 1 };

enum { JV_UI_FAIL_CAPTURE = 1, JV_UI_FAIL_IMAGE = 2 };

typedef struct jv_ui {
    const jv_cli *cli; /* the files, and the start (r resets to it) */
    jv_assets assets;
    jv_view view;

    /* Asked for. */
    jv_switches sw;
    int backend;       /* JV_BACKEND_*: asked for, then the one drawing */
    int backend_asked; /* asked for when the context was made */
    jv_scene scene;
    jv_draw draw;
    int mode;                 /* JV_SHOW_* */
    int panel, help, quit;    /* the window's */
    int pinned, pin_x, pin_y; /* a pixel of the frame (at the scale) */
    int hover, hover_x, hover_y;

    /* Shown: the last frame drawn, with its IDs, and it as mode shows it. */
    jv_capture cap;
    jv_image image;
    int fresh;             /* image changed since the window took it */
    unsigned long drawn;   /* frames drawn so far */
    double frame_ms;       /* jitterbug's time for the last: drawn and read
                              back; -1 without a clock */
    double (*clock)(void); /* seconds; NULL, or below 0: not timed */
    /* The frame's pixels by ID, as inspect counts them. */
    unsigned long px_id, px_none, px_console, px_other;
    unsigned long *pixels;                 /* [cap.count + 1]: pixels showing each ID */
    uint32_t unseen, unseen_blended;       /* draws showing no pixel */
    char message[600];                     /* the latest refusal, fallback or save */
    char png_cmd[4096], inspect_cmd[4096]; /* the last save's */
    unsigned saves;                        /* saves made, png_cmd and inspect_cmd with them */
    int stale;     /* the frame asked for failed: the one on show is not
                      what drawn_* say, so no readout, picking or save */
    int fail_next; /* a test's hook: JV_UI_FAIL_* fails the next frame */

    /* What the frame on show was drawn with. */
    jv_scene drawn_scene;
    jv_draw drawn_draw;
    int drawn_mode, have_frame;
    int clear_step;
} jv_ui;

/* The files read and the view opened as cli asks (16:9 room always
   reserved; debug IDs always on, which change no pixel), with the switches,
   camera, probes and --at given, and the --keys pressed. JV_EXIT_OK, or
   the status to exit with (a message on stderr, nothing left open). */
int jv_ui_open(jv_ui *ui, const jv_cli *cli, double (*clock)(void));
void jv_ui_close(jv_ui *ui);

/* A key (JV_KEY_* or a character; mods JV_MOD_*): 1 if it means anything. */
int jv_ui_key(jv_ui *ui, int key, int mods);

/* A setting with a list of values, one step on (dir 1) or back (-1):
   subdivision off, 8, 16 ... 512, 1023; threads 0, 1, 2, 4, 8, 16; a
   texture's palette; the clear colour (as given, black, white, magenta). */
enum { JV_STEP_SUBDIVISION, JV_STEP_THREADS, JV_STEP_PALETTE, JV_STEP_CLEAR };
void jv_ui_step(jv_ui *ui, int what, int dir);

/* A drag of (dx, dy) window pixels; unit is window pixels to the frame's
   1x pixel (to pan by what is under the mouse). */
void jv_ui_drag(jv_ui *ui, int how, float dx, float dy, float unit);
/* The wheel: steps up (positive) come closer, or zoom a texture in. */
void jv_ui_wheel(jv_ui *ui, float steps);
/* The pixel under the mouse (at the scale), or none; a click pins one. */
void jv_ui_hover(jv_ui *ui, int on, int x, int y);
void jv_ui_pin(jv_ui *ui, int x, int y);

/* Whether jv_ui_update has something to do. */
int jv_ui_pending(const jv_ui *ui);
/* Makes the view what is asked for, and draws a frame if anything drawn
   changed: 1 when the image is new, 0 when not, -1 when no context is
   left (a backend that could not be made, nor the one before it). */
int jv_ui_update(jv_ui *ui);

/* The pixel the readout is of, pinned or else under the mouse (at the
   scale): 1, or 0 for none. */
int jv_ui_picked(const jv_ui *ui, int *x, int *y);

/* What that pixel is: the line inspect --at prints for it, "at (X, Y):
   colour ..." (jv_at_line, the one function for both). "" for none. */
void jv_ui_readout(const jv_ui *ui, char *out, size_t size);

/* The command that draws the frame on show (inspect: 0, png; 1, inspect,
   --at the pixel pinned or under the mouse), written to path (png: -o,
   --ids or --buckets as the view is). 1, or 0 if it does not fit. */
int jv_ui_command(const jv_ui *ui, int inspect, const char *path, char *out, size_t size);

/* Writes the image on show to path (NULL: -o, or jb-view-N.png, N the
   first free) and, beside it, what was on show as one line of JSON
   (path's .png replaced by .json); then prints to stdout "saved PATH: W x
   H, VIEW (and JSON)", the readout's line (inspect --at's) when a pixel is
   pinned or under the mouse, the png and the inspect commands (kept in
   png_cmd, inspect_cmd) and the JSON line. 1, or 0 with message.
   The JSON: an object with "tool", "version", "jb_view_show" (the
   version of what follows, JV_UI_JSON_VERSION), "png", "view" (colour,
   ids or buckets), "input", "settings", "probes", "backend", "frame",
   "camera", "stats", "pixels" as inspect --json has them, "threads",
   "lights", "backend_asked" (software or vulkan), a mesh's "orbit"
   (yaw, pitch, distance, target, fov, rotate; null where framed or the
   default) or a texture's "zoom" and "zoom_asked" (0: fits), "pinned"
   and "at" (inspect's "at" for the pixel, or null), and "commands": "png"
   and "inspect", each {"argv": [...], "line": "..."}. */
enum { JV_UI_JSON_VERSION = 1 };
int jv_ui_save(jv_ui *ui, const char *path);

/* A command line split as a POSIX shell splits jv_ui_command's: words
   between spaces, '...' quoted, \\x escaped; into buf (as large as line)
   and argv (up to max). The words, or -1. */
int jv_ui_split(const char *line, char *buf, char **argv, int max);

/* The keys, as help lists them: the i-th line's keys and what they do, 1;
   0 past the last. */
int jv_ui_key_help(int i, const char **keys, const char **what);
void jv_ui_print_keys(FILE *f);

/* The face whose ID is at the pixel pinned or under the mouse, or -1. */
int jv_ui_face(const jv_ui *ui);

/* The next line of text s broken at spaces, the longest run of whole
   words (one at least, cut short at size - 1 bytes) whose measure is
   within width, into line (size bytes); the bytes of s it took, spaces
   after it included (0 at the end of s). For the window's text. */
size_t jv_wrap_line(const char *s, int width, int (*measure)(const char *, void *), void *user,
                    char *line, size_t size);

#endif
