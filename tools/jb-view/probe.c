/*
 * jb-view-probe: a helper for jb-view's tests (tools/jb-view/CMakeLists.txt),
 * built only with them, so that they can check what jb-view wrote pixel by
 * pixel, and make broken inputs, on every platform the tests run on (Node
 * included) without other programs.
 *
 *   jb-view-probe png FILE [--at X,Y]... [--count RRGGBB [X,Y,W,H]]...
 *                          [--colours [X,Y,W,H]] [--runs Y [X0,X1]]
 *       prints "size W x H", then a line for each query in order:
 *       "at X,Y RRGGBB", "count RRGGBB N", "colours N" (distinct colours),
 *       "runs Y: RRGGBBxN ..." (the row's runs of one colour, left to right,
 *       from X0 to X1 inclusive); a rectangle defaults to the whole image
 *   jb-view-probe head N IN OUT
 *       writes IN's first N bytes to OUT (a truncated file)
 *
 * Exit status 0, or 1 with a message. Strict C99; PNGs read by the
 * vendored stb_image (jb_tools_png), RGB(A) as 8 bits a channel.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_image.h"

static int fail(const char *what)
{
    fprintf(stderr, "jb-view-probe: %s\n", what);
    return 1;
}

static int rect(int argc, char **argv, int *i, int w, int h, int r[4])
{
    r[0] = 0;
    r[1] = 0;
    r[2] = w;
    r[3] = h;
    if (*i + 1 < argc && argv[*i + 1][0] != '-' &&
        sscanf(argv[*i + 1], "%d,%d,%d,%d", &r[0], &r[1], &r[2], &r[3]) == 4) {
        ++*i;
        if (r[0] < 0 || r[1] < 0 || r[2] < 0 || r[3] < 0 || r[0] + r[2] > w || r[1] + r[3] > h)
            return 0;
    }
    return 1;
}

static unsigned long colour(const unsigned char *p)
{
    return (unsigned long)p[0] << 16 | (unsigned long)p[1] << 8 | p[2];
}

static int png(int argc, char **argv)
{
    int w, h, n, i, r[4], x, y;
    unsigned char *px = stbi_load(argv[2], &w, &h, &n, 4);

    if (px == NULL)
        return fail("cannot read the PNG");
    printf("size %d x %d\n", w, h);
    for (i = 3; i < argc; ++i) {
        if (strcmp(argv[i], "--at") == 0 && i + 1 < argc &&
            sscanf(argv[i + 1], "%d,%d", &x, &y) == 2 && x >= 0 && y >= 0 && x < w && y < h) {
            printf("at %d,%d %06lx\n", x, y, colour(px + ((size_t)y * w + x) * 4));
            ++i;
        } else if (strcmp(argv[i], "--count") == 0 && i + 1 < argc) {
            unsigned long c = strtoul(argv[++i], NULL, 16), count = 0;

            if (!rect(argc, argv, &i, w, h, r))
                return free(px), fail("--count: a rectangle outside the image");
            for (y = r[1]; y < r[1] + r[3]; ++y)
                for (x = r[0]; x < r[0] + r[2]; ++x)
                    count += colour(px + ((size_t)y * w + x) * 4) == c;
            printf("count %06lx %lu\n", c, count);
        } else if (strcmp(argv[i], "--colours") == 0) {
            unsigned long *seen, k, m = 0;

            if (!rect(argc, argv, &i, w, h, r))
                return free(px), fail("--colours: a rectangle outside the image");
            seen = malloc(sizeof *seen * ((size_t)r[2] * r[3] + 1));
            if (seen == NULL)
                return free(px), fail("no memory");
            for (y = r[1]; y < r[1] + r[3]; ++y)
                for (x = r[0]; x < r[0] + r[2]; ++x) {
                    unsigned long c = colour(px + ((size_t)y * w + x) * 4);

                    for (k = 0; k < m && seen[k] != c; ++k)
                        ;
                    if (k == m)
                        seen[m++] = c;
                }
            printf("colours %lu\n", m);
            free(seen);
        } else if (strcmp(argv[i], "--runs") == 0 && i + 1 < argc &&
                   sscanf(argv[i + 1], "%d", &y) == 1 && y >= 0 && y < h) {
            int x0 = 0, x1 = w - 1, run = 0;
            unsigned long last = 0;

            ++i;
            if (i + 1 < argc && sscanf(argv[i + 1], "%d,%d", &x0, &x1) == 2) {
                ++i;
                if (x0 < 0 || x1 >= w || x0 > x1)
                    return free(px), fail("--runs: columns outside the image");
            }
            printf("runs %d:", y);
            for (x = x0; x <= x1 + 1; ++x) {
                unsigned long c = x <= x1 ? colour(px + ((size_t)y * w + x) * 4) : ~0ul;

                if (x > x0 && c != last) {
                    printf(" %06lxx%d", last, run);
                    run = 0;
                }
                last = c;
                ++run;
            }
            printf("\n");
        } else {
            free(px);
            return fail("usage: jb-view-probe png FILE [--at X,Y] [--count RRGGBB [X,Y,W,H]] "
                        "[--colours [X,Y,W,H]] [--runs Y [X0,X1]]");
        }
    }
    free(px);
    return 0;
}

static int head(char **argv)
{
    long n = strtol(argv[2], NULL, 10);
    FILE *in = fopen(argv[3], "rb"), *out;
    int c, ok = 1;

    if (in == NULL)
        return fail("cannot open the input");
    out = fopen(argv[4], "wb");
    if (out == NULL)
        return fclose(in), fail("cannot open the output");
    while (n-- > 0 && (c = getc(in)) != EOF)
        if (putc(c, out) == EOF)
            ok = 0;
    fclose(in);
    if (fclose(out) != 0 || !ok)
        return fail("cannot write the output");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "png") == 0)
        return png(argc, argv);
    if (argc == 5 && strcmp(argv[1], "head") == 0)
        return head(argv);
    return fail("usage: jb-view-probe png FILE [queries] | head N IN OUT");
}
