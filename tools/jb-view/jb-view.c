/*
 * jb-view: draws a .jbm mesh or a .jbt texture with jitterbug and, without
 * a window, writes what it drew or reports on it, for checking jitterbug
 * output in automated tests and by coding agents (which can read an image
 * or a report, but cannot watch a window); or shows it in a window to
 * explore (show), which prints the png and inspect commands that draw what
 * it shows.
 *
 *   jb-view png     [options] INPUT [TEXTURE.jbt]... -o FILE.png
 *   jb-view sheet   [options] INPUT [TEXTURE.jbt]... -o FILE.png
 *   jb-view inspect [options] INPUT [TEXTURE.jbt]...
 *   jb-view show    [options] INPUT [TEXTURE.jbt]...
 *   jb-view help [VERB]
 *
 * `jb-view --help` (the usage text below) says what each verb and option
 * does, the exit statuses and what is deterministic.
 *
 * The code:
 *   view.h, view.c   the core, which knows nothing of the command line or
 *                    of how frames are shown: the files read into memory,
 *                    a context with them loaded, the runtime switches
 *                    (jv_switches, applied to a live context with
 *                    jv_view_apply), the camera framed from the mesh's
 *                    bounds and an orbit (jv_orbit), and one frame drawn
 *                    and kept with its statistics and debug draw IDs
 *                    (jv_view_capture). An interactive viewer is meant to
 *                    sit on it beside the verbs, changing a switch or the
 *                    orbit on a key press and drawing the frame again.
 *   cli.h            the command line's settings and the verbs
 *   jb-view.c        the command line: usage, options, the verb chosen
 *   inspect.c        png and inspect
 *   sheet.c          sheet
 *   image.c          false colours, the first-bucket map, rescaling, and
 *                    PNGs written with the library's own writer
 *                    (jb_png_write)
 *   ui.h, ui.c       show's state, without a window: the keys and the
 *                    mouse's drags turned into switches, camera and probes,
 *                    the frame drawn again when they change, the readout,
 *                    saving and the commands that draw the same frame
 *   show.c           show's window (raylib and raygui), built only with
 *                    JB_VIEW_WINDOW
 *   show_test.c      show --self-test: ui.c driven as the window drives it
 *
 * Strict C99 against <jitterbug.h> (and <jitterbug_vk.h> where the Vulkan
 * backend is built, JB_VIEW_VK), with no other library but, for show's
 * window alone, raylib and raygui.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "ui.h"

static const char usage_head[] =
    "usage: jb-view png     [options] INPUT [TEXTURE.jbt]... -o FILE.png\n"
    "       jb-view sheet   [options] INPUT [TEXTURE.jbt]... -o FILE.png\n"
    "       jb-view inspect [options] INPUT [TEXTURE.jbt]...\n"
    "       jb-view show    [options] INPUT [TEXTURE.jbt]...\n"
    "       jb-view help [VERB]       (or VERB --help)\n"
    "Options and files may come in any order; after \"--\" every argument is a\n"
    "file, also one whose name starts with '-'. An option's value may not look\n"
    "like an option (\"-o --ids\" is refused; negative numbers are values).\n";

static const char usage_intro[] =
    "\n"
    "Draws a .jbm mesh or a .jbt texture with jitterbug, without a window, and\n"
    "writes what it drew or reports on it: for checking jitterbug's output in\n"
    "automated tests and CI, and by coding agents. Or shows it in a window to\n"
    "explore (show), which gives the png and inspect commands for what it\n"
    "shows, so that what is found there can be checked by a script.\n"
    "\n"
    "Verbs:\n"
    "  png      one frame as a PNG (-o), and its debug draw IDs (--ids) and\n"
    "           first-bucket map (--buckets)\n"
    "  sheet    one frame drawn with several runtime switches, as a grid of\n"
    "           labelled cells in one PNG\n"
    "  inspect  a report on one frame: refused calls, what was culled and why,\n"
    "           each draw's pixels and the draws left undrawn (text or --json)\n"
    "  show     a window: every switch, the camera and the probes on keys and\n"
    "           a panel, what each pixel is, and the png and inspect commands\n"
    "           for the frame on show\n"
    "\n"
    "Input:\n"
    "  INPUT is a .jbm mesh (jb-mesh) or a .jbt texture (jb-tex), told apart by\n"
    "  their first bytes. A mesh's texture slots take the .jbt files after it,\n"
    "  in order (jb-mesh prints its slots); a slot given none is drawn with a\n"
    "  two-colour checker of the slot's size. A mesh is lit by an ambient light\n"
    "  and one from the viewer's upper left, and framed by its bounds (below).\n"
    "  A texture is drawn alone as a 2D sprite in the middle of the frame, its\n"
    "  texels as they are (raw), not blended.\n";

static const char usage_switches[] =
    "\n"
    "Runtime switches (every verb; the console's look is the default):\n"
    "  --scale N           internal resolution, 1..8 (default 1)\n"
    "  --dither            dithering on (jb_set_dither)\n"
    "  --perspective       perspective-correct texturing\n"
    "  --precise           precise (sub-pixel) vertices, above 1x\n"
    "  --subdivision T     cut mesh faces longer than T 1x pixels on the screen,\n"
    "                      8..1023; 0 none (the default)\n"
    "  --widescreen        the 16:9 display (427 x 240 for 240 lines)\n"
    "  --geometry gte|float  the 3D geometry path (default gte)\n"
    "  --backend software|vulkan  the backend (default software). Without the\n"
    "                      Vulkan backend in this build (jitterbug_vk), or no\n"
    "                      Vulkan device here, it says so on stderr and draws\n"
    "                      on the software one, which draws the same pixels\n"
    "  --require-vulkan    the Vulkan backend or fail (status 1): no fallback;\n"
    "                      with --backend software it is a usage error\n"
    "  --threads N         rasterising threads, 0 (one per CPU) to 64; the\n"
    "                      default 0. The output does not depend on it\n"
    "  --size WxH          the display in 1x pixels (default 320x240; up to\n"
    "                      1024x512)\n"
    "  --clear RRGGBB      the frame's clear colour, hex (default 202838)\n"
    "  --max-primitives N  the frame's records (jb_config.max_primitives;\n"
    "                      default 8192): fewer makes a full frame refuse draws\n"
    "  --ot-size N         the scene's buckets (jb_config.ot_size; default 1024)\n"
    "  --strict            fail with status 5 when a texture slot fell back to\n"
    "                      the checker or nothing was drawn (Exit status); the\n"
    "                      frame is drawn with debug draw IDs on, as inspect\n"
    "                      draws it, so every verb gives one answer (not show)\n"
    "\n"
    "Camera (a mesh; ignored for a texture). By default the mesh's bounding\n"
    "sphere is framed whole (in the 4:3 frame; 16:9 shows more beside it),\n"
    "looking at its centre from 35 degrees round and 25 up, with the near\n"
    "and far planes just around it. Angles in degrees, distances in the\n"
    "mesh's own units:\n"
    "  --yaw A             round the target, about +y; 0 looks down -z at the\n"
    "                      mesh's front (+z side); default 35\n"
    "  --pitch A           up (positive) or down, -89..89; default 25\n"
    "  --distance D        from the target; default framed\n"
    "  --target X,Y,Z      what the camera looks at; default the bounds' centre\n"
    "  --fov A             vertical field of view, above 0 and below 180;\n"
    "                      default 60\n"
    "  --rotate X,Y,Z      the model turned about its bounds' centre: about x,\n"
    "                      then y, then z\n"
    "  --no-lights         the context's lights: full ambient, no light, so\n"
    "                      colours and texels show unlit\n"
    "\n"
    "Texture (a .jbt; ignored for a mesh):\n"
    "  --palette K         show palette K of a palette-animated texture (jb-tex\n"
    "                      --frame); default 0\n"
    "  --zoom N            the texture N times its size, 1..64; default the\n"
    "                      largest that fits nine tenths of the frame. 1 draws\n"
    "                      it as a rectangle, each texel one pixel; larger as a\n"
    "                      scaled sprite (jb_draw_sprite): a quad whose corners\n"
    "                      carry the first and last texels, which the GPU steps\n"
    "                      with its uneven steps, so texels are not all N x N\n"
    "                      pixels: some take a pixel more or less, and the last\n"
    "                      of a row or column fewer\n";

static const char usage_probes[] =
    "\n"
    "Probes (png, inspect and show; a mesh, ignored for a texture):\n"
    "  --only-face N       mesh face N alone (0 the file's first)\n"
    "  --opaque            every material with its blending off\n"
    "  --unblend-face N    face N with its blending off, every other face as it\n"
    "                      is (as inspect probes a blended face showing no ID)\n"
    "  With --opaque, --unblend-face changes nothing (every face is opaque).\n"
    "  inspect reports the frame so drawn; its own probes of blended faces\n"
    "  keep --only-face. Under --opaque it makes none (a face with no ID\n"
    "  drew no pixel). With --unblend-face it does not probe the other\n"
    "  blended faces showing no ID (the probe's material is that face's):\n"
    "  they are not known and not counted as undrawn (undrawn_unknown).\n"
    "  A face out of the mesh's range is an error (status 1), as is\n"
    "  --unblend-face without --opaque where the mesh has no material slot\n"
    "  free for the probe (65536 materials, all used).\n";

static const char usage_png[] =
    "\n"
    "png: one frame as PNGs (at least one of):\n"
    "  -o FILE             the frame, RGB, at the scale (jb_frame's pixels)\n"
    "  --ids FILE          its debug draw IDs in false colour: a colour of its\n"
    "                      own for each draw (from a hash of its ID), black\n"
    "                      where no pixel has an ID (the clear, or only blended\n"
    "                      writes), white for the console level\n"
    "  --buckets FILE      a first-bucket map: each pixel coloured by the scene\n"
    "                      bucket of the draw whose ID it has (for a face, its\n"
    "                      first polygon's), from the frame's nearest used\n"
    "                      bucket red, through green, to its farthest blue\n"
    "                      (jb_frame_stats' bucket range). A face whose\n"
    "                      polygons went into several buckets (a clipped quad's\n"
    "                      two triangles) is hatched: its colour and white in\n"
    "                      2 x 2 checks. Black where no 3D draw's ID is\n"
    "  The files must be different ones, compared before anything is written:\n"
    "  after resolving . and .., the directories and symbolic links, and for\n"
    "  files already there by identity (hard links too); on Windows by full\n"
    "  path alone, without regard to case (links are not followed there). It\n"
    "  prints each file written and its size.\n";

static const char usage_sheet[] =
    "\n"
    "sheet: one frame drawn once a cell, the cells in a grid in one PNG, each\n"
    "under its settings in jitterbug's own font (\"2x gte precise\"):\n"
    "  -o FILE             the sheet (required)\n"
    "  --cell SPEC         a cell, in order (may be given up to 64 times);\n"
    "                      default the eight: base, dither, perspective,\n"
    "                      subdivision=32, 2x, 2x,precise, float, widescreen\n"
    "  --rows LIST --cols LIST  a grid instead: each cell is its row's spec\n"
    "                      and its column's, LIST specs separated by '/' (one\n"
    "                      of the two may be left out)\n"
    "  --columns N         cells a row (default 4, or the --cols count)\n"
    "  --cell-scale N      the scale cells are shown at, 1..8 (default 1)\n"
    "  A SPEC is changes, comma separated, to the switches given as options:\n"
    "  base (none), Nx or scale=N, dither, precise, perspective (persp),\n"
    "  widescreen (16:9), each also =on, =off or no-NAME, subdivision=T (off\n"
    "  or 0 for none), gte, float, geometry=gte|float. So \"2x,precise\" is\n"
    "  the options given at 2x with precise vertices.\n"
    "  Cells are shown at the cell scale: a frame drawn at a higher scale is\n"
    "  reduced by averaging whole blocks of its pixels (at cell scale 1 a 2x\n"
    "  frame's 2 x 2 blocks, so its finer edges show smoothed), one drawn at\n"
    "  a lower scale enlarged by repeating its pixels (and scales that are not\n"
    "  multiples of each other take the pixel under each pixel's centre).\n"
    "  Each column is as wide as its widest cell or label (a 16:9 cell is\n"
    "  wider; a label is on one line), the cells in it left aligned. The\n"
    "  sheet's size is worked out before any cell is drawn, and one over\n"
    "  65535 pixels either way or 256 MiB is refused (status 1). It prints\n"
    "  the sheet's file, size and cells.\n";

static const char usage_inspect[] =
    "\n"
    "inspect: a report on one frame, drawn with debug draw IDs on (they\n"
    "change no pixel), to stdout:\n"
    "  --json              JSON instead of text (an object: input, settings,\n"
    "                      probes (with --only-face, --opaque or\n"
    "                      --unblend-face), backend, frame, camera, stats,\n"
    "                      pixels, draws, undrawn, undrawn_not_probed,\n"
    "                      undrawn_unknown, at, status)\n"
    "  --at X,Y            the pixel at (X, Y) of the frame at the scale: its\n"
    "                      colour and the draw that wrote it (up to 64 times)\n"
    "  --fail-on-undrawn   exit with status 4 when a draw was left undrawn\n"
    "  --limit N           draws listed in the text report, 0 for all\n"
    "                      (default 40; JSON lists all)\n"
    "  -o, --ids, --buckets FILE  the frame's PNGs too, as png writes them\n"
    "  The report: the input and its slots; the settings, frame and backend;\n"
    "  the camera; the frame's statistics (jb_frame_stats): draw calls,\n"
    "  refused calls (new failures only) by result with the first one's\n"
    "  function and detail, mesh faces given, recorded, clipped and\n"
    "  subdivided, what recorded nothing by reason (culled back, near, far,\n"
    "  outside, empty, dropped for a full frame: a draw stops at a full frame,\n"
    "  and a mesh's faces after the one that found it full count as dropped\n"
    "  without being examined, so some may be faces that would have been\n"
    "  culled), records by layer and the buckets used; the pixels: those with\n"
    "  a draw's ID, the console level's, those with no ID (the clear, or\n"
    "  pixels only blended draws wrote: a semi-transparent pixel writes no\n"
    "  ID) and those not the clear colour; each draw with an ID (a mesh face,\n"
    "  or the sprite): its kind, face, material, bucket, OTZ, records, pixels\n"
    "  showing its ID and flags (clipped, subdivided, buckets, blended); and\n"
    "  the draws left undrawn: those that recorded primitives but show no\n"
    "  pixel.\n"
    "  A blended face whose ID shows nowhere is probed: the frame is drawn\n"
    "  again with that face's blending off and every other face as it is (a\n"
    "  translucent face in front of it stays translucent), and it shows if\n"
    "  its ID then does (\"with its blending off\", JSON\n"
    "  pixels_unblended_in_place). The first 256 such faces are probed; any\n"
    "  more are listed as not probed and not counted as undrawn\n"
    "  (undrawn_not_probed). A probe needs a material of the face's own: one\n"
    "  past the mesh's last, or at 65536 materials one no face uses; with\n"
    "  none free the face is not known (undrawn_unknown), not counted as\n"
    "  undrawn either. Each undrawn\n"
    "  draw (the first 256) is drawn again alone, unblended, and said to be\n"
    "  \"hidden\" (it draws pixels alone: overdrawn, or sorted behind others)\n"
    "  or to have \"no pixels\" (too small or thin to cover a pixel, or only\n"
    "  transparent texels).\n"
    "  JSON strings are UTF-8: a path's valid UTF-8 as it is, and each byte\n"
    "  that is not valid UTF-8 written as \\u00XX, XX its value (so such a\n"
    "  byte reads back as U+00XX), as are control characters.\n";

static const char usage_show[] =
    "\n"
    "show: a window to explore the frame in, built where raylib 6 and raygui\n"
    "5 are found (not for WebAssembly); without them show says so and exits\n"
    "with status 1. Every runtime switch, the backend, the camera, the view\n"
    "and the probes are on keys (below) and in a panel beside the frame. The\n"
    "frame shows in colour, as debug draw IDs or as the first-bucket map (as\n"
    "png's --ids and --buckets), at the largest whole multiple of its size\n"
    "the window holds; under it, for the pixel under the mouse or pinned (a\n"
    "click pins one), the line inspect --at prints for it, word for word; the\n"
    "panel has the frame's statistics and the time jitterbug took to draw\n"
    "and read it back. jitterbug draws only when something changes. A\n"
    "texture slot without a .jbt gets the checker. 16:9 can always be\n"
    "switched on (the context is made with room for it, which changes no\n"
    "pixel).\n"
    "Saving (Ctrl+S, or the panel's Save) writes the view on show as a PNG\n"
    "and, beside it (.png replaced by .json), one line of JSON saying what was\n"
    "on show. It prints \"saved FILE: W x H, VIEW (and FILE.json)\", the\n"
    "readout's line when there is a pixel, the png command that writes the\n"
    "same bytes, the inspect command (--at that pixel) that reports that\n"
    "frame, and the JSON line; the window shows the commands. The JSON is an\n"
    "object: tool, version, jb_view_show (1, its version), png, view (colour,\n"
    "ids or buckets), and input, settings, probes, backend, frame, camera,\n"
    "stats and pixels as inspect --json has them; threads, lights,\n"
    "backend_asked (software or vulkan), a mesh's orbit (yaw, pitch,\n"
    "distance, target, fov, rotate: null for framed or not given) or a\n"
    "texture's zoom and zoom_asked (0: fits), pinned, at (inspect --json's\n"
    "\"at\" entry for the pixel, or null), and commands: png and inspect, each\n"
    "{\"argv\": [...], \"line\": \"...\"} (the line quoted for a POSIX shell),\n"
    "and \"argv_hex\" (each argument's bytes in hex) where an argument is not\n"
    "valid UTF-8, which JSON strings cannot hold whole.\n"
    "  -o FILE             where a save writes; a FILE (or its .json) already\n"
    "                      there is not written over: the save is refused.\n"
    "                      Default jb-view-N.png in the working directory, N\n"
    "                      the first for which neither N.png nor N.json is\n"
    "                      there. Nothing is written over an input\n"
    "  --at X,Y            pin the pixel at (X, Y) of the frame at the scale: the\n"
    "                      readout stays on it (a click pins another; a pin\n"
    "                      outside the frame after a change of scale is\n"
    "                      dropped, and a command names a pixel only in the\n"
    "                      frame)\n"
    "  --keys KEYS         keys pressed at the start, each character a key as\n"
    "                      listed below (\"v2d\": the IDs, at 2x, dithered)\n"
    "  --window WxH        the window's size at the start (default: the frame\n"
    "                      at 2x, and the panel)\n"
    "  --frames N          close after showing N frames (for scripts)\n"
    "  --screenshot FILE   with --frames, then write what the window shows,\n"
    "                      panel and all, as a PNG\n"
    "  --self-test         for jb-view's tests: the viewer's keys, drags,\n"
    "                      commands, backend switch and palettes driven\n"
    "                      without a window on INPUT, saves under -o's name\n"
    "                      (in every build)\n"
    "  --window-test       for jb-view's tests: frames drawn in a hidden\n"
    "                      window, and what it shows checked (status 77 where\n"
    "                      no window opens)\n";

static const char usage_tail[] =
    "\n"
    "Exit status:\n"
    "  0  done\n"
    "  1  an input could not be read or loaded, an output not written (stdout\n"
    "     included), no context or frame could be made, or a sheet would be\n"
    "     too large (a message on stderr)\n"
    "  2  the command line is wrong, or its camera options make a camera\n"
    "     jitterbug cannot take (not finite in float, the eye on its target, a\n"
    "     field of view too narrow); the message names the options\n"
    "  3  the library refused calls while drawing (in any cell of a sheet;\n"
    "     new failures only, as jb_frame_stats counts them):\n"
    "     the outputs are written and the report printed all the same, and\n"
    "     stderr names the first refusal\n"
    "  4  inspect --fail-on-undrawn: a draw was left undrawn\n"
    "  5  --strict: a texture slot was drawn with the checker, or the frame (a\n"
    "     sheet's cell) has nothing drawn: every pixel is the clear colour, with\n"
    "     no draw's ID\n"
    "  Of several, 1 wins over 3, 3 over 5 and 5 over 4.\n"
    "\n"
    "Determinism: the PNGs and the report are the same bytes for the same\n"
    "inputs and options on every platform, at every thread count and on\n"
    "either backend (the report names the backend; nothing else differs).\n";

enum { V_PNG = 1, V_SHEET = 2, V_INSPECT = 4, V_SHOW = 8, V_ALL = 15 };

static const char *const verb_names[] = {"png", "sheet", "inspect", "show"};

void jv_error(const char *fmt, ...)
{
    va_list ap;

    fprintf(stderr, "jb-view: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

void jv_first_refused(const jb_stats *s, char *out, size_t size)
{
    size_t n = strlen(s->first_refused_function);

    /* The detail names its call itself, as a rule ("jb_draw_mesh: ..."). */
    if (n > 0 && strncmp(s->first_refused_detail, s->first_refused_function, n) == 0 &&
        s->first_refused_detail[n] == ':')
        snprintf(out, size, "%s (%s)", s->first_refused_detail,
                 jb_result_string((jb_result)s->first_refused_result));
    else
        snprintf(out, size, "%s: %s (%s)", s->first_refused_function, s->first_refused_detail,
                 jb_result_string((jb_result)s->first_refused_result));
}

int jv_report_refused(const jb_stats *s, const char *where)
{
    if (s->refused == 0)
        return 0;
    char first[300];

    jv_first_refused(s, first, sizeof first);
    fprintf(stderr, "jb-view: %s%s%d call%s refused; the first: %s\n", where ? where : "",
            where ? ": " : "", s->refused, s->refused == 1 ? "" : "s", first);
    return 1;
}

/* The library's messages, on Vulkan (why it cannot run here, a failed
   device). The software backend's would only repeat the failures the
   verbs report themselves. */
static void log_stderr(void *user, const char *message)
{
    (void)user;
    fprintf(stderr, "jb-view: %s\n", message);
}

int jv_open(const jv_cli *cli, jv_assets *a, jv_view *v, int reserve_widescreen)
{
    jv_setup s = cli->setup;
    char err[512];

    s.reserve_widescreen = reserve_widescreen;
    if (s.backend == JV_BACKEND_VULKAN)
        s.log = log_stderr;
    if (!jv_assets_load(a, cli->input, cli->textures, cli->texture_count, err, sizeof err)) {
        jv_error("%s", err);
        return JV_EXIT_FAIL;
    }
    if (!jv_view_open(v, a, &s, &cli->sw, err, sizeof err)) {
        jv_error("%s", err);
        jv_assets_free(a);
        return JV_EXIT_FAIL;
    }
    if (a->kind == JV_MESH && !jv_view_camera_check(v, &cli->scene.orbit, err, sizeof err)) {
        jv_error("no camera can be made: %s", err);
        jv_view_close(v);
        jv_assets_free(a);
        return JV_EXIT_USAGE;
    }
    if (v->placeholders > 0)
        jv_error("%d of %s's %d texture slot%s given no .jbt: drawn with a checker",
                 v->placeholders, cli->input, a->slots, a->slots == 1 ? "" : "s");
    return JV_EXIT_OK;
}

unsigned long jv_coloured_pixels(const jv_cli *cli, const jv_capture *cap)
{
    jv_capture rgb = *cap;

    rgb.ids = NULL;
    return jv_visible_pixels(cli, &rgb);
}

unsigned long jv_visible_pixels(const jv_cli *cli, const jv_capture *cap)
{
    uint32_t c = cli->scene.clear;
    unsigned r = (c & 0xff) >> 3, g = (c >> 8 & 0xff) >> 3, b = (c >> 16 & 0xff) >> 3;
    size_t i, n = (size_t)cap->width * (size_t)cap->height;
    unsigned long count = 0;

    /* The clear as jb_frame shows it: 5 bits a channel, widened. */
    r = r << 3 | r >> 2;
    g = g << 3 | g >> 2;
    b = b << 3 | b >> 2;
    for (i = 0; i < n; ++i) {
        const uint8_t *p = cap->rgba + 4 * i;

        count += p[0] != r || p[1] != g || p[2] != b ||
                 (cap->ids != NULL && cap->ids[i] != JB_DEBUG_ID_NONE);
    }
    return count;
}

int jv_strict_fails(const jv_cli *cli, const jv_view *v, const jv_capture *cap, const char *where)
{
    int fails = 0;

    if (v != NULL && v->placeholders > 0) {
        jv_error("--strict: %d texture slot%s drawn with the checker for want of a .jbt",
                 v->placeholders, v->placeholders == 1 ? "" : "s");
        fails = 1;
    }
    if (cap != NULL && jv_visible_pixels(cli, cap) == 0) {
        jv_error("--strict: %s%snothing drawn: every pixel is the clear colour, with no draw's ID",
                 where ? where : "", where ? ": " : "");
        fails = 1;
    }
    return fails;
}

int jv_draw_ok(const jv_cli *cli, const jv_view *v)
{
    const jv_draw *d = &cli->draw;
    int n = v->mesh.face_count;

    if (v->assets->kind != JV_MESH)
        return 1;
    if (d->only_face >= n || d->unblend_face >= n) {
        jv_error("--%s %d: %s has %d face%s (0..%d)",
                 d->only_face >= n ? "only-face" : "unblend-face",
                 d->only_face >= n ? d->only_face : d->unblend_face, cli->input, n,
                 n == 1 ? "" : "s", n - 1);
        return 0;
    }
    /* With --opaque the face is drawn opaque anyway: no slot is needed. */
    if (d->unblend_face >= 0 && !d->opaque && jv_face_blends(v, d->unblend_face) &&
        !jv_view_can_probe(v)) {
        jv_error("--unblend-face %d: %s has no material slot free for it (65536 materials, all "
                 "used)",
                 d->unblend_face, cli->input);
        return 0;
    }
    return 1;
}

#ifndef JB_VIEW_WINDOW
int jv_show(const jv_cli *cli)
{
    (void)cli;
    jv_error("show: this build of jb-view has no window: it was built without raylib 6 and "
             "raygui 5 (or for WebAssembly). png, sheet and inspect draw the same frames");
    return JV_EXIT_FAIL;
}
#endif

/* ------------------------------------------------------------------------ */
/* The command line */

static void print_usage(FILE *f, int verbs)
{
    fputs(usage_head, f);
    if (verbs == V_ALL)
        fputs(usage_intro, f);
    if (verbs & V_PNG)
        fputs(usage_png, f);
    if (verbs & V_SHEET)
        fputs(usage_sheet, f);
    if (verbs & V_INSPECT)
        fputs(usage_inspect, f);
    if (verbs & V_SHOW) {
        fputs(usage_show, f);
        fprintf(f, "  This build has %s.\nKeys (and the mouse):\n",
#ifdef JB_VIEW_WINDOW
                "a window"
#else
                "no window"
#endif
        );
        jv_ui_print_keys(f);
    }
    if (verbs & (V_PNG | V_INSPECT | V_SHOW))
        fputs(usage_probes, f);
    fputs(usage_switches, f);
    fputs(usage_tail, f);
}

static int bad(const char *fmt, ...)
#if defined(__MINGW_PRINTF_FORMAT)
    __attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

/* A command-line error: the message and a pointer to the usage; 0. */
static int bad(const char *fmt, ...)
{
    va_list ap;

    fprintf(stderr, "jb-view: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, " (jb-view --help)\n");
    return 0;
}

static int get_int(const char *opt, const char *s, long lo, long hi, int *out)
{
    char *end;
    long n;

    errno = 0;
    n = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || errno != 0 || n < lo || n > hi)
        return bad("%s %s: a whole number %ld..%ld", opt, s, lo, hi);
    *out = (int)n;
    return 1;
}

static int get_float(const char *opt, const char *s, float *out)
{
    char *end;
    double d;

    errno = 0;
    d = strtod(s, &end);
    if (*s == '\0' || *end != '\0' || errno != 0 || !(d > -1e30 && d < 1e30))
        return bad("%s %s: a finite number", opt, s);
    *out = (float)d;
    return 1;
}

/* "A,B" or "A,B,C" into n floats. */
static int get_floats(const char *opt, const char *s, float *out, int n)
{
    char buf[128], *p, *next;
    int i;

    if (strlen(s) >= sizeof buf)
        return bad("%s %s: too long", opt, s);
    strcpy(buf, s);
    p = buf;
    for (i = 0; i < n; ++i) {
        next = strchr(p, ',');
        if ((next == NULL) != (i == n - 1))
            return bad("%s %s: %d numbers, comma separated", opt, s, n);
        if (next != NULL)
            *next++ = '\0';
        if (!get_float(opt, p, &out[i]))
            return 0;
        p = next;
    }
    return 1;
}

static int get_pair(const char *opt, const char *s, char sep, long lo1, long hi1, long lo2,
                    long hi2, int *a, int *b)
{
    char buf[64], *mid;

    if (strlen(s) >= sizeof buf || (mid = strchr(strcpy(buf, s), sep)) == NULL)
        return bad("%s %s: two whole numbers as A%cB", opt, s, sep);
    *mid++ = '\0';
    return get_int(opt, buf, lo1, hi1, a) && get_int(opt, mid, lo2, hi2, b);
}

static int get_colour(const char *opt, const char *s, uint32_t *out)
{
    char *end;
    unsigned long c;

    if (*s == '#')
        ++s;
    c = strtoul(s, &end, 16);
    if (strlen(s) != 6 || strspn(s, "0123456789abcdefABCDEF") != 6 || *end != '\0')
        return bad("%s %s: a colour as six hex digits, RRGGBB", opt, s);
    *out = JB_RGB(c >> 16 & 0xff, c >> 8 & 0xff, c & 0xff);
    return 1;
}

/* The options; an option's verbs. */
typedef struct option {
    const char *name;
    int value; /* takes one */
    int verbs;
} option;

static const option options[] = {
    {"--scale", 1, V_ALL},          {"--dither", 0, V_ALL},
    {"--perspective", 0, V_ALL},    {"--precise", 0, V_ALL},
    {"--subdivision", 1, V_ALL},    {"--widescreen", 0, V_ALL},
    {"--geometry", 1, V_ALL},       {"--backend", 1, V_ALL},
    {"--require-vulkan", 0, V_ALL}, {"--threads", 1, V_ALL},
    {"--size", 1, V_ALL},           {"--clear", 1, V_ALL},
    {"--max-primitives", 1, V_ALL}, {"--ot-size", 1, V_ALL},
    {"--yaw", 1, V_ALL},            {"--pitch", 1, V_ALL},
    {"--distance", 1, V_ALL},       {"--target", 1, V_ALL},
    {"--fov", 1, V_ALL},            {"--rotate", 1, V_ALL},
    {"--no-lights", 0, V_ALL},      {"--palette", 1, V_ALL},
    {"--zoom", 1, V_ALL},           {"-o", 1, V_ALL},
    {"--ids", 1, V_PNG | V_INSPECT}, {"--buckets", 1, V_PNG | V_INSPECT},
    {"--json", 0, V_INSPECT},       {"--at", 1, V_INSPECT | V_SHOW},
    {"--fail-on-undrawn", 0, V_INSPECT}, {"--limit", 1, V_INSPECT},
    {"--cell", 1, V_SHEET},         {"--rows", 1, V_SHEET},
    {"--cols", 1, V_SHEET},         {"--columns", 1, V_SHEET},
    {"--cell-scale", 1, V_SHEET},   {"--strict", 0, V_PNG | V_SHEET | V_INSPECT},
    {"--only-face", 1, V_PNG | V_INSPECT | V_SHOW},
    {"--opaque", 0, V_PNG | V_INSPECT | V_SHOW},
    {"--unblend-face", 1, V_PNG | V_INSPECT | V_SHOW},
    {"--keys", 1, V_SHOW},          {"--window", 1, V_SHOW},
    {"--frames", 1, V_SHOW},        {"--screenshot", 1, V_SHOW},
    {"--self-test", 0, V_SHOW},     {"--window-test", 0, V_SHOW},
};

/* A value that looks like an option (a typo such as "-o --ids"): "-" and
   a letter, or "--". Negative numbers ("-30", "-1,2,3", "-.5") are values. */
static int looks_like_option(const char *v)
{
    return v[0] == '-' && v[1] != '\0' && !(v[1] >= '0' && v[1] <= '9') && v[1] != '.';
}

/* One option and its value into cli: 1, or 0 with a message. */
static int set_option(jv_cli *cli, const char *o, const char *val)
{
    float f[3];
    int n;

    if (strcmp(o, "--scale") == 0)
        return get_int(o, val, 1, 8, &cli->sw.scale);
    if (strcmp(o, "--dither") == 0)
        return cli->sw.dither = 1;
    if (strcmp(o, "--perspective") == 0)
        return cli->sw.perspective = 1;
    if (strcmp(o, "--precise") == 0)
        return cli->sw.precise = 1;
    if (strcmp(o, "--widescreen") == 0)
        return cli->sw.widescreen = 1;
    if (strcmp(o, "--subdivision") == 0) {
        if (!get_int(o, val, 0, 1023, &n))
            return 0;
        if (n > 0 && n < 8)
            return bad("%s %s: 0, or 8..1023", o, val);
        cli->sw.subdivision = n;
        return 1;
    }
    if (strcmp(o, "--geometry") == 0) {
        if (strcmp(val, "gte") == 0)
            cli->sw.geometry = JB_GEOMETRY_GTE;
        else if (strcmp(val, "float") == 0)
            cli->sw.geometry = JB_GEOMETRY_FLOAT;
        else
            return bad("%s %s: gte or float", o, val);
        return 1;
    }
    if (strcmp(o, "--backend") == 0) {
        if (strcmp(val, "software") == 0 || strcmp(val, "soft") == 0)
            cli->backend_given = JV_BACKEND_SOFTWARE;
        else if (strcmp(val, "vulkan") == 0 || strcmp(val, "vk") == 0)
            cli->backend_given = JV_BACKEND_VULKAN;
        else
            return bad("%s %s: software or vulkan", o, val);
        cli->setup.backend = cli->backend_given;
        return 1;
    }
    if (strcmp(o, "--require-vulkan") == 0)
        return cli->setup.require_backend = 1;
    if (strcmp(o, "--strict") == 0)
        return cli->strict = 1;
    if (strcmp(o, "--threads") == 0)
        return get_int(o, val, 0, 64, &cli->sw.threads);
    if (strcmp(o, "--size") == 0)
        return get_pair(o, val, 'x', 1, 1024, 1, 512, &cli->setup.width, &cli->setup.height);
    if (strcmp(o, "--clear") == 0)
        return get_colour(o, val, &cli->scene.clear);
    if (strcmp(o, "--max-primitives") == 0)
        return get_int(o, val, 1, JB_LIMIT_MAX_PRIMITIVES, &cli->setup.max_primitives);
    if (strcmp(o, "--ot-size") == 0)
        return get_int(o, val, 1, JB_LIMIT_OT_SIZE, &cli->setup.ot_size);
    if (strcmp(o, "--yaw") == 0)
        return get_float(o, val, &cli->scene.orbit.yaw);
    if (strcmp(o, "--pitch") == 0) {
        if (!get_float(o, val, &f[0]))
            return 0;
        if (!(f[0] >= -89.0f && f[0] <= 89.0f))
            return bad("%s %s: -89..89", o, val);
        cli->scene.orbit.pitch = f[0];
        return 1;
    }
    if (strcmp(o, "--distance") == 0) {
        if (!get_float(o, val, &f[0]))
            return 0;
        if (!(f[0] > 0.0f))
            return bad("%s %s: above 0", o, val);
        cli->scene.orbit.distance = f[0];
        return 1;
    }
    if (strcmp(o, "--target") == 0) {
        if (!get_floats(o, val, f, 3))
            return 0;
        cli->scene.orbit.has_target = 1;
        cli->scene.orbit.target.x = f[0];
        cli->scene.orbit.target.y = f[1];
        cli->scene.orbit.target.z = f[2];
        return 1;
    }
    if (strcmp(o, "--fov") == 0) {
        if (!get_float(o, val, &f[0]))
            return 0;
        if (!(f[0] > 0.0f && f[0] < 180.0f))
            return bad("%s %s: above 0 and below 180", o, val);
        cli->scene.orbit.fov = f[0];
        return 1;
    }
    if (strcmp(o, "--rotate") == 0) {
        if (!get_floats(o, val, f, 3))
            return 0;
        cli->scene.orbit.rotate.x = f[0];
        cli->scene.orbit.rotate.y = f[1];
        cli->scene.orbit.rotate.z = f[2];
        return 1;
    }
    if (strcmp(o, "--no-lights") == 0) {
        cli->scene.lights = 0;
        return 1;
    }
    if (strcmp(o, "--palette") == 0)
        return get_int(o, val, 0, 65534, &cli->scene.palette);
    if (strcmp(o, "--zoom") == 0)
        return get_int(o, val, 1, 64, &cli->scene.zoom);
    if (strcmp(o, "-o") == 0)
        return (cli->out = val) != NULL;
    if (strcmp(o, "--ids") == 0)
        return (cli->ids = val) != NULL;
    if (strcmp(o, "--buckets") == 0)
        return (cli->buckets = val) != NULL;
    if (strcmp(o, "--json") == 0)
        return cli->json = 1;
    if (strcmp(o, "--at") == 0) {
        if (cli->at_count == JV_MAX_AT)
            return bad("--at: at most %d", JV_MAX_AT);
        if (!get_pair(o, val, ',', 0, 1 << 20, 0, 1 << 20, &cli->at[cli->at_count][0],
                      &cli->at[cli->at_count][1]))
            return 0;
        ++cli->at_count;
        return 1;
    }
    if (strcmp(o, "--fail-on-undrawn") == 0)
        return cli->fail_undrawn = 1;
    if (strcmp(o, "--limit") == 0)
        return get_int(o, val, 0, 1 << 30, &cli->limit);
    if (strcmp(o, "--cell") == 0) {
        if (cli->cell_count == JV_MAX_CELLS)
            return bad("--cell: at most %d", JV_MAX_CELLS);
        cli->cells[cli->cell_count++] = val;
        return 1;
    }
    if (strcmp(o, "--rows") == 0)
        return (cli->rows = val) != NULL;
    if (strcmp(o, "--cols") == 0)
        return (cli->cols = val) != NULL;
    if (strcmp(o, "--columns") == 0)
        return get_int(o, val, 1, JV_MAX_CELLS, &cli->columns);
    if (strcmp(o, "--cell-scale") == 0)
        return get_int(o, val, 1, 8, &cli->cell_scale);
    if (strcmp(o, "--only-face") == 0)
        return get_int(o, val, 0, 1 << 30, &cli->draw.only_face);
    if (strcmp(o, "--opaque") == 0)
        return cli->draw.opaque = 1;
    if (strcmp(o, "--unblend-face") == 0)
        return get_int(o, val, 0, 1 << 30, &cli->draw.unblend_face);
    if (strcmp(o, "--keys") == 0)
        return (cli->keys = val) != NULL;
    if (strcmp(o, "--window") == 0)
        return get_pair(o, val, 'x', 64, 16384, 64, 16384, &cli->window_w, &cli->window_h);
    if (strcmp(o, "--frames") == 0)
        return get_int(o, val, 1, 1 << 30, &cli->frames);
    if (strcmp(o, "--screenshot") == 0)
        return (cli->screenshot = val) != NULL;
    if (strcmp(o, "--self-test") == 0)
        return cli->self_test = 1;
    if (strcmp(o, "--window-test") == 0)
        return cli->window_test = 1;
    return bad("%s: not an option", o);
}

static int verb_bit(const char *name)
{
    int i;

    for (i = 0; i < 4; ++i)
        if (strcmp(name, verb_names[i]) == 0)
            return 1 << i;
    return 0;
}

int jv_parse(int argc, char **argv, jv_cli *cli, int *verb)
{
    int i, help = 0, rest = 0;

    memset(cli, 0, sizeof *cli);
    cli->backend_given = -1;
    jv_switches_default(&cli->sw);
    jv_setup_default(&cli->setup);
    jv_scene_default(&cli->scene);
    jv_draw_default(&cli->draw);
    cli->limit = 40;
    cli->cell_scale = 1;
    if (argc < 2) {
        print_usage(stderr, V_ALL);
        return JV_EXIT_USAGE;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_usage(stdout, V_ALL);
        return -1;
    }
    if (strcmp(argv[1], "help") == 0) {
        int v = argc > 2 ? verb_bit(argv[2]) : V_ALL;

        if (argc > 3 || v == 0) {
            bad("help %s: the verbs are png, sheet, inspect and show", argc > 2 ? argv[2] : "");
            return JV_EXIT_USAGE;
        }
        print_usage(stdout, v);
        return -1;
    }
    *verb = verb_bit(argv[1]);
    if (*verb == 0) {
        bad("%s: not a verb; the verbs are png, sheet, inspect and show", argv[1]);
        return JV_EXIT_USAGE;
    }
    cli->verb = argv[1];
    for (i = 2; i < argc; ++i) {
        const char *a = argv[i];
        size_t k;

        if (!rest && strcmp(a, "--") == 0) {
            rest = 1; /* every argument after it a file, even one with a '-' */
            continue;
        }
        if (!rest && (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0)) {
            help = 1;
            continue;
        }
        if (rest || a[0] != '-' || a[1] == '\0') {
            if (cli->input == NULL)
                cli->input = a;
            else if (cli->texture_count == JV_MAX_TEXTURES) {
                bad("more than %d textures", JV_MAX_TEXTURES);
                return JV_EXIT_USAGE;
            } else
                cli->textures[cli->texture_count++] = a;
            continue;
        }
        for (k = 0; k < sizeof options / sizeof options[0]; ++k)
            if (strcmp(a, options[k].name) == 0)
                break;
        if (k == sizeof options / sizeof options[0]) {
            bad("%s: not an option", a);
            return JV_EXIT_USAGE;
        }
        if (!(options[k].verbs & *verb)) {
            bad("%s: not an option of %s", a, cli->verb);
            return JV_EXIT_USAGE;
        }
        if (options[k].value && (i + 1 >= argc || looks_like_option(argv[i + 1]))) {
            bad("%s needs a value%s%s%s", a, i + 1 < argc ? ", not the option \"" : "",
                i + 1 < argc ? argv[i + 1] : "", i + 1 < argc ? "\"" : "");
            return JV_EXIT_USAGE;
        }
        if (!set_option(cli, a, options[k].value ? argv[++i] : NULL))
            return JV_EXIT_USAGE;
    }
    if (help) {
        print_usage(stdout, *verb);
        return -1;
    }
    if (cli->input == NULL) {
        bad("%s: no INPUT (a .jbm or .jbt)", cli->verb);
        return JV_EXIT_USAGE;
    }
    if (*verb == V_PNG && cli->out == NULL && cli->ids == NULL && cli->buckets == NULL) {
        bad("png: nothing to write: -o, --ids or --buckets");
        return JV_EXIT_USAGE;
    }
    if (*verb == V_SHEET && cli->out == NULL) {
        bad("sheet: no -o FILE");
        return JV_EXIT_USAGE;
    }
    if (*verb == V_SHOW && cli->screenshot != NULL && cli->frames == 0) {
        bad("show: --screenshot FILE needs --frames N");
        return JV_EXIT_USAGE;
    }
    if (*verb == V_SHOW && cli->self_test && cli->window_test) {
        bad("show: --self-test or --window-test, not both");
        return JV_EXIT_USAGE;
    }
    if (*verb == V_SHEET && cli->cell_count > 0 && (cli->rows != NULL || cli->cols != NULL)) {
        bad("sheet: --cell, or --rows and --cols, not both");
        return JV_EXIT_USAGE;
    }
    if (cli->setup.require_backend && cli->backend_given == JV_BACKEND_SOFTWARE) {
        bad("--require-vulkan and --backend software: one or the other");
        return JV_EXIT_USAGE;
    }
    if (cli->setup.require_backend)
        cli->setup.backend = JV_BACKEND_VULKAN;
    {
        /* One file for each output, checked before anything is written: the
           same file twice would be written over by the second. */
        const char *paths[3];
        const char *names[3] = {"-o", "--ids", "--buckets"};
        int x, y;

        paths[0] = cli->out;
        paths[1] = cli->ids;
        paths[2] = cli->buckets;
        for (x = 0; x < 3; ++x)
            for (y = x + 1; y < 3; ++y)
                if (paths[x] != NULL && paths[y] != NULL && jv_same_file(paths[x], paths[y])) {
                    bad("%s %s and %s %s are the same file", names[x], paths[x], names[y],
                        paths[y]);
                    return JV_EXIT_USAGE;
                }
    }
    return JV_EXIT_OK;
}

/* stdout written out: 1, or 0 with a message. */
static int stdout_ok(void)
{
    if (fflush(stdout) != 0 || ferror(stdout)) {
        jv_error("cannot write to stdout");
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    jv_cli cli;
    int verb = 0, status;

    jv_platform_init();
    status = jv_parse(argc, argv, &cli, &verb);
    if (status < 0)
        return stdout_ok() ? JV_EXIT_OK : JV_EXIT_FAIL;
    if (status != JV_EXIT_OK)
        return status;
    status = verb == V_PNG       ? jv_png(&cli)
             : verb == V_SHEET   ? jv_sheet(&cli)
             : verb == V_INSPECT ? jv_inspect(&cli)
             : cli.self_test     ? jv_show_self_test(&cli)
                                 : jv_show(&cli);
    /* A failure to write stdout wins over any other status but 1. */
    if (!stdout_ok())
        status = JV_EXIT_FAIL;
    return status;
}
