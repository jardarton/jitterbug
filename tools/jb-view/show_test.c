/*
 * jb-view show --self-test: the viewer's state (ui.c) driven as the window
 * drives it, with no window, in every build of jb-view. On a mesh: every
 * switch's key and the context's state after it, drags, the wheel and the
 * camera keys, a frame drawn only when something drawn changed, the view
 * modes, the readout and the probes taken from it, the backend switched
 * and back (on Vulkan the same pixels as software's; else the fallback
 * said); on a texture: its palettes stepped round and its zoom. At each of
 * several states the view is saved and the png command printed for it is
 * read back by jb-view's own parser and run, and must write the same bytes;
 * the inspect command must parse and pin the same pixel.
 *
 *   jb-view show --self-test INPUT [TEXTURE.jbt]... -o BASE [--require-vulkan]
 *
 * Saves go to BASE-NAME.png. With --require-vulkan (or --backend vulkan
 * --require-vulkan) the test starts on Vulkan and must come back to it.
 * Exit status 0 when every check passes, 1 otherwise.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ui.h"

static int checks, failures;
static const char *base;

static void expect(int ok, const char *what)
{
    ++checks;
    if (!ok) {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

static void expectf(int ok, const char *fmt, const char *arg)
{
    char what[700];

    snprintf(what, sizeof what, fmt, arg);
    expect(ok, what);
}

/* The processor's time, or -1 where there is no clock (as under
   WebAssembly with threads): not timed. */
static double seconds(void)
{
    clock_t c = clock();

    return c == (clock_t)-1 ? -1.0 : (double)c / CLOCKS_PER_SEC;
}

/* The update, which must succeed; whether it drew a new frame. */
static int update(jv_ui *ui)
{
    unsigned long before = ui->drawn;
    int r = jv_ui_update(ui);

    expectf(r >= 0, "update: %s", ui->message);
    return ui->drawn != before;
}

static void keys(jv_ui *ui, const char *k)
{
    for (; *k; ++k) {
        char what[64];

        snprintf(what, sizeof what, "key '%c' known", *k);
        expect(jv_ui_key(ui, (unsigned char)*k, 0), what);
    }
}

/* A file's bytes, or NULL. */
static unsigned char *slurp(const char *path, long *size)
{
    FILE *f = fopen(path, "rb");
    unsigned char *p = NULL;

    *size = 0;
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (*size = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (p = malloc((size_t)*size)) != NULL && fread(p, 1, (size_t)*size, f) != (size_t)*size) {
        free(p);
        p = NULL;
    }
    fclose(f);
    return p;
}

/* The view saved as BASE-name.png, and the png command printed for it run
   through jb-view's parser and png verb: the same bytes. Its inspect
   command parses, with the pixel pinned. */
static void round_trip(jv_ui *ui, const char *name)
{
    static char path[1024], kept[1100], json[1100];
    char what[1400];
    unsigned char *a, *b;
    long na, nb;
    jv_cli c;
    int verb = 0;

    snprintf(path, sizeof path, "%s-%s.png", base, name);
    snprintf(kept, sizeof kept, "%s-%s.saved.png", base, name);
    snprintf(json, sizeof json, "%s-%s.json", base, name);
    remove(path);
    remove(kept);
    remove(json);
    snprintf(what, sizeof what, "%s: saved", name);
    expect(jv_ui_save(ui, path), what);
    expect(rename(path, kept) == 0, "the saved file renamed");
    {
        /* Its JSON beside it, one line, the commands in it. */
        static char line[65536];
        FILE *f = fopen(json, "r");

        snprintf(what, sizeof what, "%s: %s written, one line with the commands", name, json);
        expect(f != NULL && fgets(line, sizeof line, f) != NULL &&
                   strncmp(line, "{\"tool\": \"jb-view\", ", 20) == 0 &&
                   strstr(line, "\"jb_view_show\": 1,") != NULL &&
                   strchr(line, '\n') == line + strlen(line) - 1 && fgetc(f) == EOF,
               what);
        if (f != NULL)
            fclose(f);
    }
    /* The commands' own argument vectors, as the JSON gives them. */
    snprintf(what, sizeof what, "%s: the png command parses: %.1000s", name,
             ui->png_cmd != NULL ? ui->png_cmd : "(none)");
    expect(ui->png_args.n > 2 &&
               jv_parse(ui->png_args.n, ui->png_args.v, &c, &verb) == JV_EXIT_OK && verb == 1,
           what);
    if (verb != 1)
        return;
    snprintf(what, sizeof what, "%s: the png command runs", name);
    expect(jv_png(&c) == JV_EXIT_OK, what);
    a = slurp(kept, &na);
    b = slurp(path, &nb);
    snprintf(what, sizeof what, "%s: the png command's file is the saved file, byte for byte",
             name);
    expect(a != NULL && b != NULL && na == nb && memcmp(a, b, (size_t)na) == 0, what);
    free(a);
    free(b);
    snprintf(what, sizeof what, "%s: the inspect command parses: %.1000s", name,
             ui->inspect_cmd != NULL ? ui->inspect_cmd : "(none)");
    expect(ui->inspect_args.n > 2 &&
               jv_parse(ui->inspect_args.n, ui->inspect_args.v, &c, &verb) == JV_EXIT_OK &&
               verb == 4,
           what);
    if (ui->pinned && ui->pin_x < ui->cap.width && ui->pin_y < ui->cap.height)
        expect(c.at_count == 1 && c.at[0][0] == ui->pin_x && c.at[0][1] == ui->pin_y,
               "the inspect command is --at the pixel pinned");
    printf("ok   round trip %s\n", name);
}

static int same_image(const jv_image *a, const jv_image *b)
{
    return a->width == b->width && a->height == b->height &&
           memcmp(a->rgba, b->rgba, (size_t)a->width * (size_t)a->height * 4) == 0;
}

static void copy_image(jv_image *dst, const jv_image *src)
{
    if (jv_image_alloc(dst, src->width, src->height, 0))
        memcpy(dst->rgba, src->rgba, (size_t)src->width * (size_t)src->height * 4);
}

/* The face at the middle of the frame, pinned: -1 if none. */
static int pin_middle(jv_ui *ui)
{
    jv_ui_pin(ui, ui->cap.width / 2, ui->cap.height / 2);
    return jv_ui_face(ui);
}

/* The backend switched (b) and back: the same image, or the fallback said. */
static void backends(jv_ui *ui, int require)
{
    int start = jb_backend(ui->view.jb), other;
    jv_image before;
    char what[800];

    copy_image(&before, &ui->image);
    keys(ui, "b");
    update(ui);
    other = jb_backend(ui->view.jb);
    if (other == start) {
        static const char said[] = "Vulkan asked for; the software backend draws instead: ";

        snprintf(what, sizeof what, "the fallback said, its reason whole: %s", ui->message);
        expect(start == JB_BACKEND_SOFTWARE && strncmp(ui->message, said, sizeof said - 1) == 0 &&
                   strstr(ui->message + sizeof said - 1, "asked for") == NULL &&
                   ui->message[sizeof said - 1] != '\0',
               what);
        expect(!require, "Vulkan reached (--require-vulkan)");
        printf("ok   backend: Vulkan asked for, %s (%s)\n", jb_backend_name(ui->view.jb),
               ui->message);
    } else {
        snprintf(what, sizeof what, "%s and %s draw the same pixels", start ? "Vulkan" : "software",
                 other ? "Vulkan" : "software");
        expect(same_image(&before, &ui->image), what);
        expect(ui->sw.scale == ui->view.on.scale && ui->view.on.dither == ui->sw.dither,
               "the switches kept in the new context");
        printf("ok   backend: %s, same pixels\n", jb_backend_name(ui->view.jb));
        keys(ui, "b");
        update(ui);
        expect(jb_backend(ui->view.jb) == start, "the backend switched back");
        expect(same_image(&before, &ui->image), "the same pixels after switching back");
    }
    jv_image_free(&before);
}

static void mesh_test(jv_ui *ui, int require)
{
    const jv_cli *cli = ui->cli;
    jv_image colour;
    jv_orbit o;
    int f, i;

    expect(update(ui), "the first frame drawn");
    expect(ui->frame_ms >= 0.0 || seconds() < 0.0, "the frame timed (where there is a clock)");
    expect(!update(ui) && !jv_ui_pending(ui), "nothing drawn again while nothing changes");
    expect(ui->image.width == 320 && ui->image.height == 240, "320 x 240 at 1x");
    round_trip(ui, "start");

    /* Each switch's key, onto the live context. */
    keys(ui, "d2pc");
    expect(jv_ui_pending(ui), "a switch changed: a frame due");
    expect(update(ui), "drawn again");
    expect(ui->view.on.dither && ui->view.on.scale == 2 && ui->view.on.precise &&
               ui->view.on.perspective,
           "dither, 2x, precise and perspective on the context");
    expect(ui->image.width == 640 && ui->image.height == 480, "640 x 480 at 2x");
    keys(ui, "w");
    update(ui);
    expect(ui->view.on.widescreen && ui->image.width == 854, "16:9: 854 wide at 2x");
    keys(ui, "ssS");
    update(ui);
    expect(ui->view.on.subdivision == 8, "subdivision 8 (s, s, S)");
    keys(ui, "gtt");
    update(ui);
    expect(ui->view.on.geometry == JB_GEOMETRY_FLOAT && ui->view.on.threads == 2,
           "float geometry, 2 threads");
    round_trip(ui, "switches");
    keys(ui, "0");
    update(ui);
    expect(ui->view.on.scale == 1 && !ui->view.on.dither && !ui->view.on.widescreen &&
               ui->view.on.subdivision == 0 && ui->view.on.geometry == JB_GEOMETRY_GTE &&
               ui->view.on.threads == 2,
           "0: the console's switches, threads kept");

    /* The camera: drags, the wheel and keys. */
    o = ui->scene.orbit;
    jv_ui_drag(ui, JV_DRAG_ORBIT, 10.0f, 1000.0f, 3.0f);
    expect(ui->scene.orbit.yaw == o.yaw - 4.0f && ui->scene.orbit.pitch == 89.0f,
           "a drag: yaw 4 degrees, pitch held at 89");
    jv_ui_drag(ui, JV_DRAG_ORBIT, 0.0f, -100.0f, 3.0f);
    jv_ui_wheel(ui, 2.0f);
    expect(ui->scene.orbit.distance > 0.0f, "the wheel: a distance");
    jv_ui_drag(ui, JV_DRAG_PAN, 30.0f, 10.0f, 2.0f);
    expect(ui->scene.orbit.has_target, "a pan: a target");
    keys(ui, "xyZ");
    expect(ui->scene.orbit.rotate.x == 15.0f && ui->scene.orbit.rotate.y == 15.0f &&
               ui->scene.orbit.rotate.z == -15.0f,
           "x y Z: the model turned");
    expect(update(ui), "the camera moved: drawn again");
    round_trip(ui, "camera");
    expect(jv_ui_key(ui, JV_KEY_LEFT, 0) && jv_ui_key(ui, JV_KEY_UP, JV_MOD_SHIFT) &&
               jv_ui_key(ui, JV_KEY_PAGE_DOWN, 0),
           "arrows, Shift+arrows and PgDn known");
    keys(ui, "f");
    expect(ui->scene.orbit.distance == 0.0f && !ui->scene.orbit.has_target, "f: framed again");
    keys(ui, "r");
    expect(memcmp(&ui->scene.orbit, &cli->scene.orbit, sizeof o) == 0, "r: the start's camera");
    update(ui);
    copy_image(&colour, &ui->image);

    /* The view modes: no frame drawn again, the images png makes. */
    keys(ui, "v");
    expect(!update(ui) && ui->fresh, "v: the IDs, from the same frame");
    expect(!same_image(&colour, &ui->image), "the IDs differ from the colours");
    round_trip(ui, "ids");
    keys(ui, "v");
    expect(!update(ui), "v: the first-bucket map, from the same frame");
    round_trip(ui, "buckets");
    keys(ui, "v");
    update(ui);
    expect(same_image(&colour, &ui->image), "v: the colours again, as they were");

    /* The readout, and the probes it gives. */
    keys(ui, "a");
    update(ui);
    f = pin_middle(ui);
    {
        char text[600];

        char at[600];
        int x, y;

        jv_ui_readout(ui, text, sizeof text);
        expect(jv_ui_picked(ui, &x, &y) && x == ui->cap.width / 2, "the pixel pinned picked");
        jv_pixel_text(&ui->view, &ui->cap, x, y, at, sizeof at);
        expect(strncmp(text, "at (", 4) == 0 && strstr(text, at) != NULL &&
                   strlen(strstr(text, at)) == strlen(at),
               "the readout: inspect --at's line");
        expectf(f >= 0 && strstr(text, "mesh face") != NULL, "the middle: a face (%s)", text);
        printf("ok   readout %s\n", text);
    }
    keys(ui, "o");
    expect(ui->draw.only_face == f, "o: that face alone");
    update(ui);
    expect(ui->cap.count == 1 && ui->cap.records[1].face == f,
           "one draw, described as that face of the mesh");
    expect(jv_ui_face(ui) == f, "the readout: the same face");
    round_trip(ui, "alone");
    keys(ui, "o");
    expect(ui->draw.only_face == -1, "o again: every face");
    keys(ui, "a");
    update(ui);
    expect(!ui->draw.opaque, "a again: the materials as they are");
    if (jv_face_blends(&ui->view, f)) {
        unsigned long before = 0, after = 0;
        size_t n = (size_t)ui->cap.width * (size_t)ui->cap.height, k;
        uint32_t id;

        for (id = 1; id <= ui->cap.count; ++id)
            if (ui->cap.records[id].face == f)
                for (k = 0; k < n; ++k)
                    before += ui->cap.ids[k] == id;
        keys(ui, "u");
        expect(ui->draw.unblend_face == f, "u: the face pinned unblended");
        update(ui);
        for (id = 1; id <= ui->cap.count; ++id)
            if (ui->cap.records[id].face == f)
                for (k = 0; k < n; ++k)
                    after += ui->cap.ids[k] == id;
        expect(before == 0 && after > 0, "a blended face shows its ID unblended alone");
        round_trip(ui, "unblend");
        keys(ui, "n");
        expect(ui->draw.unblend_face == -1 && ui->draw.only_face == -1 && !ui->draw.opaque,
               "n: no probes");
    } else {
        keys(ui, "u");
        expect(ui->draw.unblend_face == -1 && strstr(ui->message, "does not blend") != NULL,
               "u on a face that does not blend: refused, said");
    }

    /* The clear and the lights. */
    keys(ui, "kl");
    expect(update(ui), "the clear and the lights: drawn again");
    round_trip(ui, "clear-lights");
    keys(ui, "kkkl");
    update(ui);
    expect(same_image(&colour, &ui->image), "the clear and the lights back as they were");

    /* The panel and the help, which draw nothing. */
    keys(ui, "mh");
    expect(!ui->panel && ui->help && !jv_ui_pending(ui), "m and h: the window's alone");
    jv_ui_key(ui, JV_KEY_ESCAPE, 0);
    jv_ui_key(ui, JV_KEY_ESCAPE, 0);
    expect(!ui->help && !ui->pinned && !ui->quit, "Esc closes the help, then unpins");
    keys(ui, "m");

    /* Scales 1..8, the pinned pixel kept on the same place. */
    jv_ui_pin(ui, 100, 50);
    for (i = 8; i >= 1; --i) {
        char k[2] = {0, 0}, what[64];

        k[0] = (char)('0' + i);
        keys(ui, k);
        update(ui);
        snprintf(what, sizeof what, "%dx: a %d x %d frame", i, 320 * i, 240 * i);
        expect(ui->view.on.scale == i && ui->image.width == 320 * i, what);
    }
    expect(ui->pin_x == 100 && ui->pin_y == 50, "the pin back where it was at 1x");

    backends(ui, require);
    keys(ui, "2d");
    update(ui);
    backends(ui, require);
    round_trip(ui, "backend");
    jv_image_free(&colour);
}

static void texture_test(jv_ui *ui)
{
    jv_image first;
    int z, p;

    expect(update(ui), "the first frame drawn");
    copy_image(&first, &ui->image);
    keys(ui, "o");
    expect(strstr(ui->message, "texture") != NULL, "o on a texture: said");
    if (ui->view.palettes > 1) {
        for (p = 1; p <= ui->view.palettes; ++p) {
            char what[64];

            keys(ui, "]");
            snprintf(what, sizeof what, "]: palette %d", p % ui->view.palettes);
            expect(ui->scene.palette == p % ui->view.palettes, what);
            update(ui);
            if (p < ui->view.palettes)
                expect(!same_image(&first, &ui->image), "another palette, other pixels");
        }
        expect(same_image(&first, &ui->image), "round the palettes: palette 0 again");
        keys(ui, "[");
        expect(ui->scene.palette == ui->view.palettes - 1, "[: the last palette");
        update(ui);
        round_trip(ui, "palette");
    } else {
        keys(ui, "]");
        expect(strstr(ui->message, "one palette") != NULL, "] with one palette: said");
    }
    z = jv_view_zoom(&ui->view, &ui->scene);
    jv_ui_wheel(ui, 1.0f);
    expect(ui->scene.zoom == z + 1, "the wheel: zoomed in by one");
    keys(ui, "--");
    expect(ui->scene.zoom == z - 1 || (z == 1 && ui->scene.zoom == 1), "-: zoomed out");
    update(ui);
    round_trip(ui, "zoom");
    keys(ui, "f");
    expect(ui->scene.zoom == 0, "f: the zoom that fits");
    keys(ui, "2v");
    update(ui);
    round_trip(ui, "texture-ids");
    jv_image_free(&first);
}

/* ---- What the review asked for, each on its own ---- */

static int measure6(const char *text, void *user)
{
    (void)user;
    return (int)strlen(text) * 6;
}

/* jv_wrap_line on a long text with runs of spaces across a line buffer's
   end: no byte written past the buffer, every word kept, in order. */
static void wrap_test(void)
{
    static char text[3000], kept[3000];
    struct {
        char line[512];
        unsigned char canary[32];
    } b;
    unsigned char want[32];
    size_t n = 0, k = 0, used, i;
    const char *p = text;
    int lines = 0, intact, short_lines = 1;

    memset(text, 'a', 500), n = 500;
    memset(text + n, ' ', 40), n += 40; /* across byte 511 */
    memset(text + n, 'b', 700), n += 700;
    memset(text + n, ' ', 600), n += 600;
    memcpy(text + n, "c d '/a path/with spaces'", 25), n += 25;
    memset(text + n, ' ', 3), n += 3;
    text[n] = '\0';
    memset(b.canary, 0x5a, sizeof b.canary);
    while ((used = jv_wrap_line(p, 600, measure6, NULL, b.line, sizeof b.line)) > 0 &&
           lines < 100) {
        for (i = 0; b.line[i]; ++i)
            if (b.line[i] != ' ')
                kept[k++] = b.line[i];
        short_lines &= strlen(b.line) < sizeof b.line;
        p += used;
        ++lines;
    }
    /* memcmp, not a loop: emscripten's LLVM at -O3 -msimd128 folds a loop
       comparing 32 bytes into two i8x16.bitmask results joined wrongly (a
       shift of 16 by the first mask), so it found the canary broken when
       every byte was intact. */
    memset(want, 0x5a, sizeof want);
    intact = memcmp(b.canary, want, sizeof want) == 0;
    kept[k] = '\0';
    for (i = 0, n = 0; text[i]; ++i)
        if (text[i] != ' ')
            text[n++] = text[i];
    text[n] = '\0';
    expect(intact && short_lines, "wrapping: nothing written past the line");
    expect(*p == '\0' && strcmp(kept, text) == 0 && lines < 100,
           "wrapping: every word kept, in order");
    printf("ok   wrapping: %d lines\n", lines);
}

static void touch(const char *path)
{
    FILE *f = fopen(path, "wb");

    if (f != NULL)
        fclose(f);
}

/* Saves that would write over something: refused, nothing written; the
   default names skip a number whose .png or .json is there. */
static void save_test(jv_ui *ui)
{
    char png[1100], json[1100], other[1100];
    jv_cli c = *ui->cli;
    const jv_cli *keep = ui->cli;

    snprintf(png, sizeof png, "%s-taken.png", base);
    snprintf(json, sizeof json, "%s-taken.json", base);
    remove(png);
    touch(json);
    expect(!jv_ui_save(ui, png) && strstr(ui->message, "there already") != NULL &&
               !jv_path_taken(png),
           "a save over a .json there already: refused, no .png written");
    remove(json);
    touch(png);
    expect(!jv_ui_save(ui, png) && strstr(ui->message, "there already") != NULL &&
               !jv_path_taken(json),
           "a save over a .png there already: refused, no .json written");
    expect(!jv_ui_save(ui, ui->cli->input), "a save over the input: refused");
    /* A symbolic link where the JSON would go (made by the test where
       there are links): refused, what it names left as it was. */
    snprintf(other, sizeof other, "%s-link.json", base);
    if (jv_path_taken(other)) {
        snprintf(png, sizeof png, "%s-link.png", base);
        expect(!jv_ui_save(ui, png) && !jv_path_taken(png),
               "a save whose .json is a link: refused");
    }
    /* Default names. */
    c.out = NULL;
    ui->cli = &c;
    snprintf(other, sizeof other, "%s-default-", base);
    ui->save_prefix = other;
    snprintf(json, sizeof json, "%s-default-1.json", base);
    touch(json);
    expect(jv_ui_save(ui, NULL), "a save by the default name");
    snprintf(png, sizeof png, "%s-default-1.png", base);
    snprintf(json, sizeof json, "%s-default-2.png", base);
    expect(!jv_path_taken(png) && jv_path_taken(json),
           "the default name skips N with a .json there: -default-2.png");
    /* Another viewer's .png at -default-3 (made before this one could): 4. */
    snprintf(png, sizeof png, "%s-default-3.png", base);
    touch(png);
    snprintf(json, sizeof json, "%s-default-4.json", base);
    expect(jv_ui_save(ui, NULL) && jv_path_taken(json),
           "the default name skips N with a .png there: -default-4");
    snprintf(json, sizeof json, "%s-default-3.json", base);
    expect(!jv_path_taken(json), "nothing written beside the .png there");
    ui->save_prefix = NULL;
    ui->cli = keep;
    printf("ok   saves that would write over files refused\n");
}

/* --unblend-face needs a material slot of its own, but not under --opaque
   (jv_draw_ok), on a mesh made to have none free. */
static void probe_rules_test(jv_ui *ui)
{
    jv_cli c = *ui->cli;
    int slot = ui->view.probe_slot, f;

    for (f = 0; f < ui->view.mesh.face_count && !jv_face_blends(&ui->view, f); ++f)
        ;
    if (f == ui->view.mesh.face_count)
        return;
    ui->view.probe_slot = -1;
    c.draw.unblend_face = f;
    c.draw.opaque = 0;
    expect(!jv_draw_ok(&c, &ui->view), "--unblend-face with no slot free: refused");
    c.draw.opaque = 1;
    expect(jv_draw_ok(&c, &ui->view), "--unblend-face --opaque with no slot free: taken");
    ui->view.probe_slot = slot;
    printf("ok   --unblend-face's slot needed only without --opaque\n");
}

/* Stale: the face under the pin is not looked for (u says so). */
static int blended_ok(jv_ui *ui)
{
    int before = ui->draw.unblend_face;

    keys(ui, "u");
    if (ui->draw.unblend_face != before) {
        keys(ui, "u");
        return 0;
    }
    return 1;
}

/* A frame that fails, and an image that cannot be made: the frame on show
   stays with what it was drawn with, marked stale (no readout, picking or
   save), until a frame succeeds. */
static void failure_test(jv_ui *ui)
{
    jv_image before;
    unsigned long drawn;
    char text[600];

    update(ui);
    jv_ui_pin(ui, ui->cap.width / 2, ui->cap.height / 2);
    copy_image(&before, &ui->image);
    drawn = ui->drawn;
    ui->fail_next = JV_UI_FAIL_CAPTURE;
    keys(ui, "d");
    expect(jv_ui_update(ui) == 0 && ui->stale && ui->drawn == drawn, "a failed frame: stale");
    jv_ui_readout(ui, text, sizeof text);
    expect(text[0] == '\0' && jv_ui_face(ui) < 0, "stale: no readout, no picking");
    expect(!jv_ui_save(ui, NULL) && strstr(ui->message, "not the one asked for") != NULL,
           "stale: no save");
    expect(!jv_ui_pending(ui), "a failed frame is not tried again until something changes");
    expect(same_image(&before, &ui->image), "the frame before stays on show");
    keys(ui, "d");
    expect(jv_ui_update(ui) == 1 && !ui->stale && same_image(&before, &ui->image),
           "the next frame: consistent again");
    /* The image of a new frame cannot be made: the frame is not kept. */
    ui->fail_next = JV_UI_FAIL_IMAGE;
    keys(ui, "d");
    expect(jv_ui_update(ui) == 0 && ui->stale && ui->drawn == drawn + 1 &&
               same_image(&before, &ui->image),
           "a frame whose image failed: not committed, stale");
    keys(ui, "d");
    update(ui);
    /* The image of another view mode cannot be made. */
    ui->fail_next = JV_UI_FAIL_IMAGE;
    keys(ui, "v");
    expect(jv_ui_update(ui) == 0 && ui->stale && same_image(&before, &ui->image),
           "a view whose image failed: stale");
    keys(ui, "vv");
    expect(jv_ui_update(ui) == 1 && !ui->stale && same_image(&before, &ui->image),
           "the colours again: consistent");
    /* A change of scale that fails, then a change of view: not the image of
       the 2x frame with the 3x settings, but the frame drawn afresh (or,
       failing again, still stale). */
    ui->fail_next = JV_UI_FAIL_CAPTURE;
    keys(ui, "3");
    expect(jv_ui_update(ui) == 0 && ui->stale, "a failed change of scale: stale");
    ui->fail_next = JV_UI_FAIL_CAPTURE;
    keys(ui, "v");
    expect(jv_ui_update(ui) == 0 && ui->stale && !jv_ui_save(ui, NULL) && blended_ok(ui),
           "then a change of view, failing too: still stale, no save, no picking");
    keys(ui, "v");
    expect(jv_ui_update(ui) == 1 && !ui->stale && ui->image.width == 960 &&
               ui->shown_sw.scale == 3 && ui->shown_mode == ui->mode,
           "then a change of view: the 3x frame drawn afresh, its image 960 wide");
    round_trip(ui, "after-failure");
    expect(strstr(ui->png_cmd, "--scale 3") != NULL, "its command: --scale 3");
    keys(ui, "vv2");
    update(ui);
    jv_image_free(&before);
    printf("ok   failures leave the frame on show stale, then consistent\n");
}

/* Angles of any size reduced in constant time; values the command line
   cannot take not given to it; a pin outside the frame after a change of
   scale dropped. */
static void range_test(const jv_cli *cli)
{
    jv_cli c = *cli;
    jv_ui ui;

    c.scene.orbit.yaw = 1e15f;
    c.scene.orbit.rotate.x = 1e15f;
    c.scene.orbit.rotate.y = -1e15f;
    c.scene.orbit.rotate.z = 9.999999999e29f; /* the most the option takes */
    c.at_count = 0;
    if (jv_ui_open(&ui, &c, NULL) != JV_EXIT_OK) {
        expect(0, "open with angles of 1e15");
        return;
    }
    update(&ui);
    keys(&ui, "xY");
    jv_ui_drag(&ui, JV_DRAG_ORBIT, 10.0f, 0.0f, 1.0f);
    expect(ui.scene.orbit.rotate.x > -180.0f && ui.scene.orbit.rotate.x <= 180.0f &&
               ui.scene.orbit.rotate.y > -180.0f && ui.scene.orbit.rotate.y <= 180.0f &&
               ui.scene.orbit.yaw > -180.0f && ui.scene.orbit.yaw <= 180.0f,
           "angles of +-1e15 turned: reduced, at once");
    update(&ui);
    jv_ui_pin(&ui, 1 << 20, 1 << 20);
    round_trip(&ui, "range");
    expect(ui.inspect_args.n > 0 && strstr(ui.inspect_cmd, "--at") == NULL,
           "a pin outside the frame: no --at");
    jv_ui_pin(&ui, 300, 200);
    keys(&ui, "8");
    update(&ui);
    expect(ui.pinned && ui.pin_x == 2400, "a pin in the frame kept at 8x");
    jv_ui_pin(&ui, 2559, 1919);
    keys(&ui, "1");
    update(&ui);
    jv_ui_pin(&ui, 1 << 20, 1 << 20);
    keys(&ui, "8");
    update(&ui);
    expect(!ui.pinned, "a pin outside the frame dropped at a change of scale");
    jv_ui_close(&ui);

    /* A target near the limit: a pan past what --target takes is refused,
       said, and what is saved is what the command line gives back. */
    c = *cli;
    c.at_count = 0;
    c.scene.orbit.has_target = 1;
    c.scene.orbit.target.x = 9.99e29f;
    c.scene.orbit.target.y = c.scene.orbit.target.z = 0.0f;
    c.scene.orbit.distance = 9e29f;
    if (jv_ui_open(&ui, &c, NULL) != JV_EXIT_OK) {
        expect(0, "open with a target of 9.99e29");
        return;
    }
    update(&ui);
    expect(jv_ui_key(&ui, JV_KEY_RIGHT, JV_MOD_SHIFT) && ui.scene.orbit.target.x == 9.99e29f &&
               strstr(ui.message, "outside what --target takes") != NULL,
           "a pan past --target's range: not moved, said");
    jv_ui_wheel(&ui, -9.0f);
    expect(ui.scene.orbit.distance == 9e29f &&
               strstr(ui.message, "outside what --distance takes") != NULL,
           "farther past --distance's range: not changed, said");
    update(&ui);
    round_trip(&ui, "edge");
    jv_ui_close(&ui);
}

/* On Vulkan: what differs there, kept short (lavapipe is slow): the
   switches and a view mode drawn on Vulkan and saved, and the backend
   switched to software and back, the same pixels. */
static void vk_test(jv_ui *ui)
{
    expect(update(ui), "the first frame drawn");
    keys(ui, "2dpc");
    update(ui);
    round_trip(ui, "vk");
    keys(ui, "v");
    update(ui);
    round_trip(ui, "vk-ids");
    keys(ui, "v");
    update(ui);
    backends(ui, 1);
}

int jv_show_self_test(const jv_cli *cli)
{
    jv_ui ui;
    int status, mesh;

    base = cli->out != NULL ? cli->out : "jb-view-self-test";
    status = jv_ui_open(&ui, cli, seconds);
    if (status != JV_EXIT_OK)
        return status;
    printf("jb-view show --self-test %s: %s, %s\n", cli->input,
           ui.assets.kind == JV_MESH ? "a mesh" : "a texture", jb_backend_name(ui.view.jb));
    mesh = ui.assets.kind == JV_MESH;
    if (mesh && cli->setup.require_backend) {
        vk_test(&ui);
    } else if (mesh) {
        mesh_test(&ui, 0);
        failure_test(&ui);
        save_test(&ui);
        probe_rules_test(&ui);
    } else {
        texture_test(&ui);
    }
    jv_ui_close(&ui);
    if (mesh && !cli->setup.require_backend)
        range_test(cli);
    wrap_test();
    printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? JV_EXIT_FAIL : JV_EXIT_OK;
}
