// Rectangles (jbi_rect_rec) and lines (jbi_line_rec) at 1x, for draw.comp,
// which includes this after its record readers, floor_div, blend, the
// dither matrix and its pixel buffer px with put(). Each function applies
// one record to the eight pixels px holds, from column x0 of row y, by
// setup.h's closed forms ("Rectangles", "Lines at 1x"), which
// src/soft/raster.c's draw_rect and draw_line step along.

// A drawn pixel over dst: the 5-bit channels, blended by semi_mode with
// semi, and set_mask (with a texel's bit 15, stp) or'ed in.
uint rl_write(uint dst, int r, int g, int b, bool semi, int semi_mode, uint stp, uint set_mask)
{
    uint out_px = semi ? blend(dst, r, g, b, semi_mode)
                       : uint(r) | uint(g) << 5 | uint(b) << 10;
    return (out_px | stp | set_mask) & 0xffffu;
}

// A rectangle: every pixel in its bounds (which hold the clip), never
// dithered. Textured, pixel (x, y) takes the texel (u + du (x - ox),
// v + dv (y - oy)), each taken modulo 256 and through the window
// (tex_fetch, texture.glsl; du and dv are -1 where flipped, and u may be
// 256 with an x-flip), kept where it is 0; its colour raw or modulated,
// min((t c) >> 7, 31), its bit 15 or'ed in and alone semi-transparent.
// Untextured, the colour's top five bits.
void draw_rect(uint base, int y, int x0)
{
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return;
    int xl, xr;

    if (!row_part(false, x0, rec_int(base, 2u), rec_int(base, 4u) + 1, xl, xr))
        return;
    uint mode = staging[base + 1u], set_mask = staging[base + 8u];
    int semi_mode = rec_int(base, 7u);
    int c[3] = int[3](rec_int(base, 9u), rec_int(base, 10u), rec_int(base, 11u));
    bool textured = staging[base + REC_DEPTH] != 0u, semi = (mode & RM_SEMI) != 0u;
    int ox = rec_int(base, 22u), u = rec_int(base, 24u), du = rec_int(base, 26u);
    uint tv = uint(rec_int(base, 25u) + (y - rec_int(base, 23u)) * rec_int(base, 27u));

    for (int x = xl; x < xr; ++x) {
        uint i = uint(x - x0), dst = px_get(i);

        if ((mode & RM_CHECK_MASK) != 0u && (dst & 0x8000u) != 0u)
            continue;
        if (!textured) {
            put(i, rl_write(dst, c[0] >> 3, c[1] >> 3, c[2] >> 3, semi, semi_mode, 0u, set_mask));
            if (DEPTH && !semi && (mode & RM_ZCONST) != 0u)
                zput(i, staging[base + REC_ZBITS]);
            continue;
        }
        uint texel = tex_fetch(base, uint(u + (x - ox) * du), tv), stp = texel & 0x8000u;
        int ch[3];

        if (texel == 0u)
            continue; // transparent
        for (uint k = 0u; k < 3u; ++k) {
            int t = int((texel >> (5u * k)) & 31u);

            ch[k] = (mode & RM_RAW) != 0u ? t : min((t * c[k]) >> 7, 31);
        }
        put(i, rl_write(dst, ch[0], ch[1], ch[2], semi && stp != 0u, semi_mode, stp, set_mask));
        if (DEPTH && !(semi && stp != 0u) && (mode & RM_ZCONST) != 0u)
            zput(i, staging[base + REC_ZBITS]);
    }
}

// The minor offset at step i of a line (num = i d, steps > 0): the
// nearest, an exact half up (half_up, along x) or down (along y).
int rl_line_minor(int num, int steps, bool half_up)
{
    return floor_div(2 * num + steps - (half_up ? 0 : 1), 2 * steps);
}

// Step i's pixel at (x, y), over dst (which line_put has mask checked):
// the colour c + i cs (exact, as soft's stepping), dithered with
// JBI_RM_DITHER (flat lines too), blended and masked.
uint line_pixel(uint base, int i, int x, int y, uint dst)
{
    uint mode = staging[base + 1u];
    int ch[3];

    for (uint k = 0u; k < 3u; ++k) {
        int c = jbi_w_hi32(jbi_w_addw64(rec_wide(base, 22u + 2u * k),
                                        jbi_w_mulw64(rec_wide(base, 28u + 2u * k),
                                                     jbi_w_from32(i))));

        if ((mode & RM_DITHER) != 0u)
            c = clamp(c + dither_matrix[(y & 3) * 4 + (x & 3)], 0, 255);
        ch[k] = c >> 3;
    }
    return rl_write(dst, ch[0], ch[1], ch[2], (mode & RM_SEMI) != 0u, rec_int(base, 7u), 0u,
                    staging[base + 8u]);
}

// Step i's pixel at x (in px), unless the mask check keeps the pixel
// there, and its depth (depth.glsl) where the pipeline writes depth and
// the pixel is written without a blend. The mask is checked once, before
// anything is written, as draw_rect and apply_tri check it: with the
// pixel functions checking it a second time, Intel's Windows driver
// 101.2145 for the UHD Graphics 630 drew semi-transparent lines without
// their blend in the DEPTH pipelines with PX_SHARED (docs/determinism.md).
void line_put(uint base, int i, int x, int y, int x0)
{
    uint xi = uint(x - x0), mode = staging[base + 1u], dst = px_get(xi), z;

    if ((mode & RM_CHECK_MASK) != 0u && (dst & 0x8000u) != 0u)
        return;
    put(xi, line_pixel(base, i, x, y, dst));
    if (DEPTH && (mode & RM_SEMI) == 0u && depth_line_bits(base, LINE_Z, i, z))
        zput(xi, z);
}

// A line: one pixel a step, step i at major coordinate a + sgn i, so a
// pixel's step is fixed by its major coordinate; drawn if its minor
// coordinate is the step's and it is in the bounds. Along x, each of the
// eight columns has its own step; along y, row y has one.
void draw_line(uint base, int y, int x0)
{
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return;
    int xl, xr;

    if (!row_part(false, x0, rec_int(base, 2u), rec_int(base, 4u) + 1, xl, xr))
        return;
    int ax = rec_int(base, 34u), ay = rec_int(base, 35u);
    int dx = rec_int(base, 36u), dy = rec_int(base, 37u);
    int steps = rec_int(base, 38u), sgn = rec_int(base, 40u);

    if (rec_int(base, 39u) != 0) { // along x: steps > 0
        for (int x = xl; x < xr; ++x) {
            int i = sgn * (x - ax);

            if (i >= 0 && i <= steps && ay + rl_line_minor(i * dy, steps, true) == y)
                line_put(base, i, x, y, x0);
        }
        return;
    }
    // along y, or one pixel (steps 0)
    int i = steps > 0 ? sgn * (y - ay) : 0;
    int x = steps > 0 ? ax + rl_line_minor(i * dx, steps, false) : ax;

    if (i >= 0 && i <= steps && (steps > 0 || y == ay) && x >= xl && x < xr)
        line_put(base, i, x, y, x0);
}
