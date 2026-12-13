/*
 * jb-view's sheet verb (cli.h): one frame drawn with several settings,
 * laid out as a grid of cells in one PNG, each under a label with its
 * settings drawn in jitterbug's own font (jb_draw_text), so the image
 * says what it shows.
 *
 * A cell is the switches given on the command line with its own changes
 * (a spec: "2x,precise"). Cells are shown at the cell scale (--cell-scale,
 * default 1): a frame drawn at a higher scale is reduced by averaging
 * whole blocks of pixels (a 2x frame's 2 x 2 blocks at cell scale 1, so
 * its finer edges show as smoother ones), one at a lower scale enlarged by
 * repeating its pixels; scales that are not multiples take the nearest
 * pixel (the one under each pixel's centre). Each column is as wide as its
 * widest cell or label (a 16:9 cell is wider than a 4:3 one; a label is on
 * one line), the cells in it left aligned. The sheet's size is worked out
 * before anything is drawn, and a sheet over 65535 pixels either way or
 * 256 MiB is refused.
 */
#include "cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GAP = 4 }; /* 1x pixels around and between cells */

#define SHEET_BG JB_RGB(24, 24, 24)
#define LABEL_INK JB_RGB(232, 232, 232)

static const char *const default_cells[] = {
    "base", "dither", "perspective", "subdivision=32", "2x", "2x,precise", "float", "widescreen",
};

static int switch_value(const char *v, int *on)
{
    if (v == NULL || strcmp(v, "on") == 0 || strcmp(v, "1") == 0) {
        *on = 1;
        return 1;
    }
    if (strcmp(v, "off") == 0 || strcmp(v, "0") == 0) {
        *on = 0;
        return 1;
    }
    return 0;
}

static int parse_int(const char *s, int *out)
{
    char *end;
    long n;

    if (s == NULL || *s == '\0')
        return 0;
    n = strtol(s, &end, 10);
    if (*end != '\0' || n < -1000000 || n > 1000000)
        return 0;
    *out = (int)n;
    return 1;
}

/* One change ("2x", "dither", "subdivision=32") onto sw: 1, or 0 for one
   it does not know. tok is changed. */
static int apply_token(jv_switches *sw, char *tok)
{
    char *value = strchr(tok, '=');
    size_t len;
    int n, on;

    if (value != NULL)
        *value++ = '\0';
    len = strlen(tok);
    if (*tok == '\0' || strcmp(tok, "base") == 0 || strcmp(tok, "-") == 0)
        return value == NULL;
    if (value == NULL && len >= 2 && tok[len - 1] == 'x') {
        tok[len - 1] = '\0';
        if (!parse_int(tok, &n) || n < 1 || n > 8)
            return 0;
        sw->scale = n;
        return 1;
    }
    if (strcmp(tok, "scale") == 0) {
        if (!parse_int(value, &n) || n < 1 || n > 8)
            return 0;
        sw->scale = n;
        return 1;
    }
    if (strcmp(tok, "gte") == 0 || strcmp(tok, "float") == 0) {
        sw->geometry = tok[0] == 'g' ? JB_GEOMETRY_GTE : JB_GEOMETRY_FLOAT;
        return value == NULL;
    }
    if (strcmp(tok, "geometry") == 0) {
        if (value == NULL || (strcmp(value, "gte") != 0 && strcmp(value, "float") != 0))
            return 0;
        sw->geometry = value[0] == 'g' ? JB_GEOMETRY_GTE : JB_GEOMETRY_FLOAT;
        return 1;
    }
    if (strcmp(tok, "subdivision") == 0 || strcmp(tok, "subdiv") == 0) {
        if (value != NULL && strcmp(value, "off") == 0)
            n = 0;
        else if (!parse_int(value, &n) || (n != 0 && (n < 8 || n > 1023)))
            return 0;
        sw->subdivision = n;
        return 1;
    }
    if (strncmp(tok, "no-", 3) == 0) {
        if (value != NULL)
            return 0;
        tok += 3;
        on = 0;
    } else if (!switch_value(value, &on)) {
        return 0;
    }
    if (strcmp(tok, "dither") == 0)
        sw->dither = on;
    else if (strcmp(tok, "precise") == 0)
        sw->precise = on;
    else if (strcmp(tok, "perspective") == 0 || strcmp(tok, "persp") == 0)
        sw->perspective = on;
    else if (strcmp(tok, "widescreen") == 0 || strcmp(tok, "16:9") == 0)
        sw->widescreen = on;
    else
        return 0;
    return 1;
}

/* spec, comma-separated changes, onto sw: 1, or 0 with a message. */
static int apply_spec(jv_switches *sw, const char *spec)
{
    char buf[256], word[256], *tok, *next;

    if (strlen(spec) >= sizeof buf) {
        jv_error("cell \"%s\": too long", spec);
        return 0;
    }
    strcpy(buf, spec);
    for (tok = buf; tok != NULL; tok = next) {
        next = strchr(tok, ',');
        if (next != NULL)
            *next++ = '\0';
        strcpy(word, tok);
        if (!apply_token(sw, tok)) {
            jv_error("cell \"%s\": \"%s\" is not a change jb-view knows (jb-view help sheet)",
                     spec, word);
            return 0;
        }
    }
    return 1;
}

/* The specs of a list "a/b/c": their count, or -1 with a message. */
static int split_list(const char *list, char specs[][256], int max)
{
    int n = 0;
    const char *p = list;

    for (;;) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);

        if (n == max || len >= 256) {
            jv_error("\"%s\": more than %d cells, or one too long", list, max);
            return -1;
        }
        memcpy(specs[n], p, len);
        specs[n][len] = '\0';
        ++n;
        if (slash == NULL)
            return n;
        p = slash + 1;
    }
}

typedef struct cell {
    jv_switches sw;
    char label[160];
    int w1x, h1x; /* the frame in 1x pixels */
    int label_w;  /* the label's strip in 1x pixels: its text on one line */
} cell;

enum { LABEL_H = 12, SHEET_BUDGET_MIB = 256 };

/* A cell's label strip, label_w x LABEL_H 1x pixels drawn by a software
   context of its own, put at (x, y) of the sheet at scale. */
static int draw_label(const cell *c, int scale, jv_image *sheet, int x, int y)
{
    jb_config cfg;
    jb_context *jb;
    jb_result r;
    const uint8_t *rgba;
    jv_image big;
    int fw = 0, fh = 0, ok;

    memset(&cfg, 0, sizeof cfg);
    cfg.width = c->label_w;
    cfg.height = LABEL_H;
    cfg.threads = 1;
    jb = jb_create(&cfg, &r);
    if (jb == NULL) {
        jv_error("labels: cannot make a context: %s", jb_result_string(r));
        return 0;
    }
    if (jb_begin_frame(jb, SHEET_BG) != JB_OK) {
        jv_error("labels: %s", jb_error_string(jb));
        jb_destroy(jb);
        return 0;
    }
    jb_draw_text(jb, 2, 2, LABEL_INK, c->label);
    if (jb_end_frame(jb) != JB_OK || (rgba = jb_frame(jb, &fw, &fh)) == NULL) {
        jv_error("labels: %s", jb_error_string(jb));
        jb_destroy(jb);
        return 0;
    }
    ok = jv_image_rescale(&big, rgba, fw, fh, 1, scale);
    jb_destroy(jb);
    if (!ok)
        return 0;
    jv_image_blit(sheet, x, y, big.rgba, big.width, big.height);
    jv_image_free(&big);
    return 1;
}

int jv_sheet(const jv_cli *cli)
{
    static char rows[JV_MAX_CELLS][256], cols[JV_MAX_CELLS][256];
    cell *cells;
    int n, nr = 1, nc = 1, i, wide = 0, refused = 0, strict = 0, status, grid;
    int columns, nrows, slot_h = 0, strip_h, gap, S = cli->cell_scale;
    int col_w[JV_MAX_CELLS], xs[JV_MAX_CELLS], ys[JV_MAX_CELLS];
    long long w, h, bytes;
    jv_assets a;
    jv_view v;
    jv_image sheet;
    char err[512];

    memset(&sheet, 0, sizeof sheet);
    grid = cli->rows != NULL || cli->cols != NULL;
    if (grid) {
        strcpy(rows[0], "base");
        strcpy(cols[0], "base");
        if ((cli->rows != NULL && (nr = split_list(cli->rows, rows, JV_MAX_CELLS)) < 0) ||
            (cli->cols != NULL && (nc = split_list(cli->cols, cols, JV_MAX_CELLS)) < 0))
            return JV_EXIT_USAGE;
        if (nr * nc > JV_MAX_CELLS) {
            jv_error("%d x %d cells: at most %d", nr, nc, JV_MAX_CELLS);
            return JV_EXIT_USAGE;
        }
        n = nr * nc;
        columns = nc;
    } else {
        n = cli->cell_count > 0 ? cli->cell_count
                                : (int)(sizeof default_cells / sizeof default_cells[0]);
        columns = 4;
    }
    if (cli->columns > 0)
        columns = cli->columns;
    if (columns > n)
        columns = n;
    cells = calloc((size_t)n, sizeof *cells);
    if (cells == NULL) {
        jv_error("no memory");
        return JV_EXIT_FAIL;
    }
    for (i = 0; i < n; ++i) {
        int ok;
        cell *c = &cells[i];

        c->sw = cli->sw;
        if (grid)
            ok = apply_spec(&c->sw, rows[i / nc]) && apply_spec(&c->sw, cols[i % nc]);
        else
            ok = apply_spec(&c->sw, cli->cell_count > 0 ? cli->cells[i] : default_cells[i]);
        if (!ok) {
            free(cells);
            return JV_EXIT_USAGE;
        }
        jv_switches_label(&c->sw, c->label, sizeof c->label);
        wide |= c->sw.widescreen;
        /* The frame's size in 1x pixels (jb_frame_size): the display, or
           round(height x 16 / 9) wide with widescreen. */
        c->w1x = c->sw.widescreen ? (cli->setup.height * 32 + 9) / 18 : cli->setup.width;
        c->h1x = cli->setup.height;
        c->label_w = 8 * (int)strlen(c->label) + 4;
    }
    /* The whole sheet's size first: each column as wide as its widest
       frame or label, each row as high as the highest frame. */
    memset(col_w, 0, sizeof col_w);
    for (i = 0; i < n; ++i) {
        int cw = (cells[i].w1x > cells[i].label_w ? cells[i].w1x : cells[i].label_w) * S;

        col_w[i % columns] = cw > col_w[i % columns] ? cw : col_w[i % columns];
        slot_h = cells[i].h1x * S > slot_h ? cells[i].h1x * S : slot_h;
    }
    nrows = (n + columns - 1) / columns;
    gap = GAP * S;
    strip_h = LABEL_H * S;
    w = gap;
    for (i = 0; i < columns; ++i)
        w += col_w[i] + gap;
    h = (long long)nrows * (strip_h + slot_h) + (long long)(nrows + 1) * gap;
    bytes = w * h * 4;
    if (w > 65535 || h > 65535 || bytes > (long long)SHEET_BUDGET_MIB << 20) {
        jv_error("the sheet would be %lld x %lld pixels (%lld MiB): at most 65535 each way (a "
                 "PNG's limit) and %d MiB; fewer cells, other --columns, a smaller --cell-scale "
                 "or --size",
                 w, h, (bytes + (1 << 20) - 1) >> 20, SHEET_BUDGET_MIB);
        free(cells);
        return JV_EXIT_FAIL;
    }
    for (i = 0; i < n; ++i) {
        xs[i] = i % columns == 0 ? gap : xs[i - 1] + col_w[(i - 1) % columns] + gap;
        ys[i] = gap + (i / columns) * (strip_h + slot_h + gap);
    }
    if (!jv_image_alloc(&sheet, (int)w, (int)h, SHEET_BG)) {
        free(cells);
        return JV_EXIT_FAIL;
    }
    status = jv_open(cli, &a, &v, wide);
    if (status != JV_EXIT_OK) {
        jv_image_free(&sheet);
        free(cells);
        return status;
    }
    status = JV_EXIT_FAIL;
    if (v.assets->kind == JV_TEXTURE && cli->scene.palette >= (v.palettes > 0 ? v.palettes : 1)) {
        jv_error("--palette %d: %s has %d palette%s", cli->scene.palette, cli->input, v.palettes,
                 v.palettes == 1 ? "" : "s");
        goto done;
    }
    if (cli->strict && v.placeholders > 0)
        strict = jv_strict_fails(cli, &v, NULL, NULL);
    /* --strict judges each cell with its IDs, as png and inspect do. */
    if (cli->strict && !jv_view_ids(&v, 1, err, sizeof err)) {
        jv_error("%s", err);
        goto done;
    }
    /* Each cell drawn, put in its place at the cell scale, and labelled. */
    for (i = 0; i < n; ++i) {
        jv_capture cap;
        jv_image im;
        char where[200];
        int ok;

        snprintf(where, sizeof where, "cell %d (%s)", i + 1, cells[i].label);
        if (!jv_view_apply(&v, &cells[i].sw, err, sizeof err) ||
            !jv_view_capture(&v, &cli->scene, NULL, &cap, err, sizeof err)) {
            jv_error("%s: %s", where, err);
            goto done;
        }
        if (cap.width != cells[i].w1x * cells[i].sw.scale ||
            cap.height != cells[i].h1x * cells[i].sw.scale) {
            jv_error("%s: a %d x %d frame, not the %d x %d expected", where, cap.width,
                     cap.height, cells[i].w1x * cells[i].sw.scale,
                     cells[i].h1x * cells[i].sw.scale);
            jv_capture_free(&cap);
            goto done;
        }
        if (cap.stats.refused > 0)
            refused |= jv_report_refused(&cap.stats, where);
        if (cli->strict && jv_visible_pixels(cli, &cap) == 0)
            strict |= jv_strict_fails(cli, NULL, &cap, where);
        ok = jv_image_rescale(&im, cap.rgba, cap.width, cap.height, cells[i].sw.scale, S);
        jv_capture_free(&cap);
        if (!ok)
            goto done;
        jv_image_blit(&sheet, xs[i], ys[i] + strip_h, im.rgba, im.width, im.height);
        jv_image_free(&im);
        if (!draw_label(&cells[i], S, &sheet, xs[i], ys[i]))
            goto done;
    }
    if (!jv_write_png(cli->out, &sheet))
        goto done;
    printf("%s: %d x %d, %d cells\n", cli->out, sheet.width, sheet.height, n);
    status = refused ? JV_EXIT_REFUSED : strict ? JV_EXIT_STRICT : JV_EXIT_OK;
done:
    jv_view_close(&v);
    jv_assets_free(&a);
    jv_image_free(&sheet);
    free(cells);
    return status;
}
