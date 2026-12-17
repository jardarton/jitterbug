/*
 * afterglow-headless: the reel without a window, through afterglow.h alone:
 * frame hashes (FNV-1a 64 over the RGBA8 the player shows, as expected.txt
 * has them), PNGs, and the check against expected.txt that the tests run.
 *
 *   afterglow-headless [--guided | --scale S] [--start N] [--frames N]
 *                      [--step N] [--threads N] [--png DIR]
 *                      [--expect FILE | --record FILE]
 *   afterglow-headless --help
 *
 *   --guided      the Guided tour (always 960 x 720; its reference is
 *                 expected.txt's "Guided" run)
 *   --scale S     1 to 8: at 1 the console preset (dither and fog, flags
 *                 3, the "1x" run), above it the enhanced preset (precise
 *                 vertices and perspective-correct textures too, flags 23;
 *                 the "3x" run at 3). Default 1.
 *   --start N     the first frame, 0 to 2219 (default 0)
 *   --frames N    how many frames, from --start every --step (default: to
 *                 the end of the reel)
 *   --step N      the stride, 1 to 2220 (default 1)
 *   --threads N   every context's threads, 1 to 64 (default: the player's
 *                 own, 2 at 1x and 8 above; afterglow_set_threads)
 *   --png DIR     writes each frame to DIR/NNN.png (DIR must exist); when
 *                 one command plays all three runs (--expect with neither
 *                 --guided nor --scale), to DIR/1x-NNN.png,
 *                 DIR/3x-NNN.png and DIR/guided-NNN.png
 *   --expect FILE checks each frame's hash against FILE (expected.txt):
 *                 with neither --guided nor --scale, the frames of all
 *                 three runs (1x, 3x and Guided), else the chosen one's
 *   --record FILE writes FILE again: every frame of all three runs, in
 *                 expected.txt's format (the art tool's, build.sh; each
 *                 run from a fresh player, as its separate processes are)
 *
 * Without --expect and --record it prints "FRAME HASH" lines under the
 * run's header, as expected.txt has them. Exit status 0, 1 on a frame that
 * does not match (each printed) or one not drawn, 2 on a bad command line
 * or reference file. Every run plays on one player, as the page's worker
 * does: the presets follow each other with no afterglow_shutdown between
 * them, and the frames are seeks.
 */
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jitterbug.h>

#include "afterglow.h"

enum { RUNS = 3 };
/* The runs as expected.txt names them, in its order. */
static const char *const run_names[RUNS] = {"1x", "3x", "Guided"};

static void usage(FILE *to)
{
    fprintf(to, "usage: afterglow-headless [--guided | --scale S] [--start N] [--frames N] [--step N]\n"
                "                          [--threads N] [--png DIR] [--expect FILE | --record FILE]\n"
                "--png DIR writes DIR/NNN.png for each frame, or DIR/1x-NNN.png, DIR/3x-NNN.png and\n"
                "DIR/guided-NNN.png when --expect plays all three runs (neither --guided nor --scale).\n"
                "The options are described at the top of examples/afterglow/main_headless.c.\n");
}

/* A whole number in [lo, hi], or -1 (with a message naming the option). */
static long number(const char *option, const char *text, long lo, long hi)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || v < lo || v > hi) {
        fprintf(stderr, "afterglow-headless: %s %s: want a whole number from %ld to %ld\n", option, text,
                lo, hi);
        return -1;
    }
    return v;
}

/* The flags and scale render() takes for a run. */
static int run_flags(int run, int scale)
{
    if (run == 2)
        return GUIDED | DITHER | FOG;
    return DITHER | FOG | (scale > 1 ? PRECISE | PERSPECTIVE : 0);
}

/* Hashes of the reference, per run, or NULL for a frame it does not have. */
typedef struct {
    int have[RUNS][LENGTH];
    uint64_t hash[RUNS][LENGTH];
} reference;

static int parse_hex(const char *s, uint64_t *out)
{
    uint64_t v = 0;
    int n;

    for (n = 0; n < 16; ++n) {
        int c = s[n], d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else
            return 0;
        v = v << 4 | (uint64_t)d;
    }
    *out = v;
    return 1;
}

/* expected.txt: runs headed "# NAME ...", then "FRAME HASH" lines. */
static int load_reference(const char *path, reference *ref)
{
    char line[256];
    int run = -1, lineno = 0;
    FILE *f = fopen(path, "r");

    if (f == NULL) {
        fprintf(stderr, "afterglow-headless: %s: cannot open\n", path);
        return 0;
    }
    memset(ref, 0, sizeof *ref);
    while (fgets(line, sizeof line, f) != NULL) {
        char *p = line, *end;
        long frame;
        ++lineno;
        p[strcspn(p, "\r\n")] = '\0';
        if (p[0] == '#') {
            int i;
            run = -1;
            for (i = 0; i < RUNS; ++i) {
                size_t n = strlen(run_names[i]);
                if (strncmp(p + 2, run_names[i], n) == 0 && p[1] == ' ' && p[2 + n] == ' ')
                    run = i;
            }
            if (run < 0) {
                fprintf(stderr, "afterglow-headless: %s:%d: not a run's header\n", path, lineno);
                fclose(f);
                return 0;
            }
            continue;
        }
        if (p[0] == '\0')
            continue;
        errno = 0;
        frame = strtol(p, &end, 10);
        if (run < 0 || errno != 0 || end == p || *end != ' ' || frame < 0 || frame >= LENGTH ||
            strlen(end + 1) != 16 || !parse_hex(end + 1, &ref->hash[run][frame]) || ref->have[run][frame]) {
            fprintf(stderr, "afterglow-headless: %s:%d: not FRAME HASH under a header\n", path, lineno);
            fclose(f);
            return 0;
        }
        ref->have[run][frame] = 1;
    }
    fclose(f);
    return 1;
}

typedef struct {
    int start, frames, step;
    const char *png;
    int png_run_names; /* the run's name before each PNG's frame number */
    const reference *ref; /* NULL: print */
    FILE *out;
} pass;

/* One run's frames (run: its place in the reference; scale: 1 to 8, but
   Guided's own), printed, written, or checked. Returns the mismatches, or
   -1 when a frame was not drawn or not written. */
static int play(int run, int scale, const pass *p)
{
    int output = run == 2 ? 3 : scale, flags = run_flags(run, scale);
    int i, bad = 0, checked = 0;

    if (run == 2)
        scale = 1;
    if (p->ref == NULL) {
        if (run == 2)
            fprintf(p->out, "# Guided RGBA FNV-1a 64, frame hash\n");
        else
            fprintf(p->out, "# %dx RGBA FNV-1a 64, frame hash\n", scale);
    }
    for (i = 0; i < p->frames; ++i) {
        int frame = p->start + i * p->step;
        const uint8_t *pixels = render(frame, flags, scale);
        uint64_t hash;
        if (pixels == NULL) {
            fprintf(stderr, "afterglow-headless: %s frame %d not drawn\n", run_names[run], frame);
            return -1;
        }
        hash = afterglow_hash(pixels, output);
        if (p->png != NULL) {
            static const char *const png_names[RUNS] = {"1x-", "3x-", "guided-"};
            const char *prefix = p->png_run_names ? png_names[run] : "";
            char name[4096];
            if (snprintf(name, sizeof name, "%s/%s%03d.png", p->png, prefix, frame) >= (int)sizeof name ||
                jb_png_write(name, pixels, 320 * output, 240 * output, 0) != JB_OK) {
                fprintf(stderr, "afterglow-headless: %s/%s%03d.png not written\n", p->png, prefix, frame);
                return -1;
            }
        }
        if (p->ref == NULL) {
            fprintf(p->out, "%03d %016" PRIx64 "\n", frame, hash);
            continue;
        }
        if (!p->ref->have[run][frame]) {
            fprintf(stderr, "afterglow-headless: the reference has no %s frame %d\n", run_names[run], frame);
            return -1;
        }
        ++checked;
        if (hash != p->ref->hash[run][frame]) {
            printf("%s frame %d: %016" PRIx64 ", expected %016" PRIx64 "\n", run_names[run], frame, hash,
                   p->ref->hash[run][frame]);
            ++bad;
        }
    }
    if (p->ref != NULL)
        printf("%s: %d of %d frames match (frames %d to %d, every %d)\n", run_names[run], checked - bad,
               checked, p->start, p->start + (p->frames - 1) * p->step, p->step);
    return bad;
}

int main(int argc, char **argv)
{
    long start = 0, frames = -1, step = 1, scale = 1, threads = 0;
    int guided = 0, scale_given = 0, i, run, bad = 0;
    const char *png = NULL, *expect = NULL, *record = NULL;
    static reference ref;
    pass p;

    for (i = 1; i < argc; ++i) {
        const char *o = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(o, "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(o, "--guided") == 0) {
            guided = 1;
            continue;
        }
        if (v == NULL || (strcmp(o, "--scale") != 0 && strcmp(o, "--start") != 0 &&
                          strcmp(o, "--frames") != 0 && strcmp(o, "--step") != 0 &&
                          strcmp(o, "--threads") != 0 && strcmp(o, "--png") != 0 &&
                          strcmp(o, "--expect") != 0 && strcmp(o, "--record") != 0)) {
            fprintf(stderr, "afterglow-headless: %s: %s\n", o, v == NULL ? "wants a value" : "unknown option");
            usage(stderr);
            return 2;
        }
        ++i;
        if (strcmp(o, "--png") == 0)
            png = v;
        else if (strcmp(o, "--expect") == 0)
            expect = v;
        else if (strcmp(o, "--record") == 0)
            record = v;
        else {
            long n;
            if (strcmp(o, "--scale") == 0)
                n = scale = number(o, v, 1, 8), scale_given = 1;
            else if (strcmp(o, "--start") == 0)
                n = start = number(o, v, 0, LENGTH - 1);
            else if (strcmp(o, "--frames") == 0)
                n = frames = number(o, v, 1, LENGTH);
            else if (strcmp(o, "--step") == 0)
                n = step = number(o, v, 1, LENGTH);
            else
                n = threads = number(o, v, 1, 64);
            if (n < 0)
                return 2;
        }
    }
    if ((guided && scale_given) || (expect != NULL && record != NULL)) {
        fprintf(stderr, "afterglow-headless: %s\n",
                guided && scale_given ? "--guided and --scale: one or the other" : "--expect and --record: one or the other");
        return 2;
    }
    if (record != NULL && (guided || scale_given || start != 0 || frames >= 0 || step != 1 || png != NULL)) {
        fprintf(stderr, "afterglow-headless: --record writes every frame of every run, alone\n");
        return 2;
    }
    if (expect != NULL && scale_given && scale != 1 && scale != 3) {
        fprintf(stderr, "afterglow-headless: --expect: the reference has 1x and 3x runs, not %ldx\n", scale);
        return 2;
    }
    if (frames < 0)
        frames = (LENGTH - 1 - start) / step + 1;
    if (start + (frames - 1) * step >= LENGTH) {
        fprintf(stderr, "afterglow-headless: frames %ld to %ld: the reel ends at %d\n", start,
                start + (frames - 1) * step, LENGTH - 1);
        return 2;
    }
    if (expect != NULL && !load_reference(expect, &ref))
        return 2;

    afterglow_set_threads((int)threads);
    p.start = (int)start;
    p.frames = (int)frames;
    p.step = (int)step;
    p.png = png;
    p.png_run_names = expect != NULL && !guided && !scale_given;
    p.ref = expect != NULL ? &ref : NULL;
    p.out = stdout;

    if (record != NULL) {
        /* Each run from a fresh player into a temporary file, put in the
           reference's place only when all three were drawn. */
        char tmp[4096];
        if (snprintf(tmp, sizeof tmp, "%s.new", record) >= (int)sizeof tmp ||
            (p.out = fopen(tmp, "w")) == NULL) {
            fprintf(stderr, "afterglow-headless: %s.new: cannot open\n", record);
            return 1;
        }
        for (run = 0; run < RUNS && bad == 0; ++run) {
            afterglow_prepare();
            bad = play(run, run == 1 ? 3 : 1, &p);
            afterglow_shutdown();
        }
        if (fclose(p.out) != 0 || bad != 0) {
            fprintf(stderr, "afterglow-headless: %s not written\n", record);
            return 1;
        }
        remove(record); /* rename does not replace a file on Windows */
        if (rename(tmp, record) != 0) {
            fprintf(stderr, "afterglow-headless: %s not written\n", record);
            return 1;
        }
        printf("afterglow-headless: wrote %s (%d frames of each run)\n", record, LENGTH);
        return 0;
    }

    /* The runs: --guided's, --scale's, or with neither all three for
       --expect and the 1x one to print. */
    afterglow_prepare();
    for (run = 0; run < RUNS; ++run) {
        int r, at = run == 1 ? 3 : 1;
        if (guided || scale_given) {
            if (guided != (run == 2) || (scale_given && run != (scale == 3)))
                continue;
            at = (int)scale;
        } else if (expect == NULL && run != 0)
            continue;
        r = play(run, at, &p);
        if (r < 0) {
            afterglow_shutdown();
            return 1;
        }
        bad += r;
    }
    afterglow_shutdown();
    if (expect != NULL && bad != 0) {
        printf("afterglow-headless: %d frames differ from %s\n", bad, expect);
        return 1;
    }
    return 0;
}
