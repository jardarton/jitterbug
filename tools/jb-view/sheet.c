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
 * pixel. Each column is as wide as its widest cell (a 16:9 cell is wider
 * than a 4:3 one), the cells in it left aligned.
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
    jv_image image; /* at the cell scale */
} cell;

/* label wrapped at spaces into lines of at most max characters; the
   count of lines. */
static int wrap(const char *label, int max, char *out, size_t size)
{
    int lines = 1, col = 0;
    size_t o = 0;
    const char *p = label;

    while (*p) {
        const char *end = strchr(p, ' ');
        int len = end ? (int)(end - p) : (int)strlen(p);

        if (col > 0 && col + 1 + len > max) {
            if (o + 1 < size)
                out[o++] = '\n';
            ++lines;
            col = 0;
        } else if (col > 0) {
            if (o + 1 < size)
                out[o++] = ' ';
            ++col;
        }
        if (o + (size_t)len < size) {
            memcpy(out + o, p, (size_t)len);
            o += (size_t)len;
        }
        col += len;
        p += len;
        while (*p == ' ')
            ++p;
    }
    out[o < size ? o : size - 1] = '\0';
    return lines;
}

/* The labels' strips, each its column's width w[i] x (8 lines + 4) 1x
   pixels, drawn by a software context of its own and put above the cell. */
static int draw_labels(const cell *cells, int n, const int *w, int lines, int scale,
                       jv_image *sheet, const int *xs, const int *ys)
{
    jb_config c;
    jb_context *jb = NULL;
    jb_result r;
    int i;

    for (i = 0; i < n; ++i) {
        char text[256];
        const uint8_t *rgba;
        jv_image big;
        int fw = 0, fh = 0;

        if (jb == NULL || i == 0 || w[i] != w[i - 1]) {
            jb_destroy(jb);
            memset(&c, 0, sizeof c);
            c.width = w[i];
            c.height = 8 * lines + 4;
            c.threads = 1;
            jb = jb_create(&c, &r);
            if (jb == NULL) {
                jv_error("labels: cannot make a context: %s", jb_result_string(r));
                return 0;
            }
        }
        wrap(cells[i].label, w[i] / 8 - 1, text, sizeof text);
        if (jb_begin_frame(jb, SHEET_BG) != JB_OK) {
            jv_error("labels: %s", jb_error_string(jb));
            jb_destroy(jb);
            return 0;
        }
        jb_draw_text(jb, 2, 2, LABEL_INK, text);
        if (jb_end_frame(jb) != JB_OK || (rgba = jb_frame(jb, &fw, &fh)) == NULL) {
            jv_error("labels: %s", jb_error_string(jb));
            jb_destroy(jb);
            return 0;
        }
        if (!jv_image_rescale(&big, rgba, fw, fh, 1, scale)) {
            jb_destroy(jb);
            return 0;
        }
        jv_image_blit(sheet, xs[i], ys[i], big.rgba, big.width, big.height);
        jv_image_free(&big);
    }
    jb_destroy(jb);
    return 1;
}

int jv_sheet(const jv_cli *cli)
{
    static char rows[JV_MAX_CELLS][256], cols[JV_MAX_CELLS][256];
    cell *cells;
    int n, nr = 1, nc = 1, i, wide = 0, refused = 0, status = JV_EXIT_FAIL, grid;
    int columns, slot_h = 0, lines = 1, strip_h, S = cli->cell_scale;
    int *xs, *col_w, *label_w;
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
    xs = calloc((size_t)n * 4, sizeof *xs);
    if (cells == NULL || xs == NULL) {
        jv_error("no memory");
        free(cells);
        free(xs);
        return JV_EXIT_FAIL;
    }
    for (i = 0; i < n; ++i) {
        int ok;

        cells[i].sw = cli->sw;
        if (grid)
            ok = apply_spec(&cells[i].sw, rows[i / nc]) && apply_spec(&cells[i].sw, cols[i % nc]);
        else
            ok = apply_spec(&cells[i].sw, cli->cell_count > 0 ? cli->cells[i] : default_cells[i]);
        if (!ok) {
            free(cells);
            free(xs);
            return JV_EXIT_USAGE;
        }
        jv_switches_label(&cells[i].sw, cells[i].label, sizeof cells[i].label);
        wide |= cells[i].sw.widescreen;
    }
    if (!jv_open(cli, &a, &v, wide)) {
        free(cells);
        free(xs);
        return JV_EXIT_FAIL;
    }
    if (v.assets->kind == JV_TEXTURE && cli->scene.palette >= (v.palettes > 0 ? v.palettes : 1)) {
        jv_error("--palette %d: %s has %d palette%s", cli->scene.palette, cli->input, v.palettes,
                 v.palettes == 1 ? "" : "s");
        goto done;
    }
    /* Each cell's frame, at the cell scale. */
    for (i = 0; i < n; ++i) {
        jv_capture cap;
        int ok;

        if (!jv_view_apply(&v, &cells[i].sw, err, sizeof err) ||
            !jv_view_capture(&v, &cli->scene, NULL, &cap, err, sizeof err)) {
            jv_error("cell %d (%s): %s", i + 1, cells[i].label, err);
            goto done;
        }
        if (cap.stats.refused > 0) {
            char where[200];

            snprintf(where, sizeof where, "cell %d (%s)", i + 1, cells[i].label);
            refused |= jv_report_refused(&cap.stats, where);
        }
        ok = jv_image_rescale(&cells[i].image, cap.rgba, cap.width, cap.height,
                              cells[i].sw.scale, S);
        jv_capture_free(&cap);
        if (!ok)
            goto done;
        slot_h = cells[i].image.height > slot_h ? cells[i].image.height : slot_h;
    }
    /* Each column's width (columns <= n), and the labels' lines at it. */
    col_w = xs + 2 * n;
    label_w = xs + 3 * n;
    for (i = 0; i < n; ++i)
        if (cells[i].image.width > col_w[i % columns])
            col_w[i % columns] = cells[i].image.width;
    for (i = 0; i < n; ++i) {
        char text[256];
        int l;

        label_w[i] = col_w[i % columns] / S;
        l = wrap(cells[i].label, label_w[i] / 8 - 1, text, sizeof text);
        lines = l > lines ? l : lines;
    }
    strip_h = (8 * lines + 4) * S;
    {
        int nrows = (n + columns - 1) / columns, gap = GAP * S, c;
        long w = gap, h;

        for (c = 0; c < columns; ++c)
            w += col_w[c] + gap;
        h = (long)nrows * (strip_h + slot_h) + (long)(nrows + 1) * gap;

        if (w > 65535 || h > 65535) {
            jv_error("the sheet would be %ld x %ld pixels, more than a PNG of jb_png_write's "
                     "65535 each way (fewer cells, other --columns or a smaller --cell-scale)",
                     w, h);
            goto done;
        }
        if (!jv_image_alloc(&sheet, (int)w, (int)h, SHEET_BG))
            goto done;
        for (i = 0; i < n; ++i) {
            xs[i] = i % columns == 0 ? gap : xs[i - 1] + col_w[(i - 1) % columns] + gap;
            xs[n + i] = gap + (i / columns) * (strip_h + slot_h + gap);
            jv_image_blit(&sheet, xs[i], xs[n + i] + strip_h, cells[i].image.rgba,
                          cells[i].image.width, cells[i].image.height);
        }
    }
    if (!draw_labels(cells, n, label_w, lines, S, &sheet, xs, xs + n) ||
        !jv_write_png(cli->out, &sheet))
        goto done;
    printf("%s: %d x %d, %d cells\n", cli->out, sheet.width, sheet.height, n);
    status = refused ? JV_EXIT_REFUSED : JV_EXIT_OK;
done:
    jv_view_close(&v);
    jv_assets_free(&a);
    for (i = 0; i < n; ++i)
        jv_image_free(&cells[i].image);
    jv_image_free(&sheet);
    free(cells);
    free(xs);
    return status;
}
