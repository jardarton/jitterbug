// Rectangles (jbi_rect_rec) and lines (jbi_line_rec) at 1x, for draw.comp,
// which includes this after its record readers, floor_div, blend and the
// dither matrix. Each function applies one record to the eight pixels px
// an invocation owns, from column x0 of row y, by setup.h's closed forms
// ("Rectangles", "Lines at 1x"), which src/soft/raster.c's draw_rect and
// draw_line step along.

// A drawn pixel over dst: the 5-bit channels, blended by semi_mode with
// semi, and set_mask (with a texel's bit 15, stp) or'ed in.
uint rl_write(uint dst, int r, int g, int b, bool semi, int semi_mode, uint stp, uint set_mask)
{
    uint out_px = semi ? blend(dst, r, g, b, semi_mode)
                       : uint(r) | uint(g) << 5 | uint(b) << 10;
    return (out_px | stp | set_mask) & 0xffffu;
}

// A rectangle: every pixel in its bounds (which hold the clip), never
// dithered. Only untextured ones are queued so far (draw.c,
// jbi_vk_draws); a textured one's texel, at (u + du (x - ox),
// v + dv (y - oy)) through the window, would come where `texel` is
// marked, with its transparency and bit 15 (stp, semi only where set).
void draw_rect(uint base, int y, int x0, inout uint px[8])
{
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return;
    int xl = max(rec_int(base, 2u), x0), xr = min(rec_int(base, 4u) + 1, x0 + 8);
    uint mode = staging[base + 1u], set_mask = staging[base + 8u];
    int semi_mode = rec_int(base, 7u);
    // untextured: the colour's top five bits
    int r = rec_int(base, 9u) >> 3, g = rec_int(base, 10u) >> 3, b = rec_int(base, 11u) >> 3;

    for (int x = xl; x < xr; ++x) {
        uint i = uint(x - x0), dst = px[i];

        if ((mode & RM_CHECK_MASK) != 0u && (dst & 0x8000u) != 0u)
            continue;
        // texel: none untextured
        px[i] = rl_write(dst, r, g, b, (mode & RM_SEMI) != 0u, semi_mode, 0u, set_mask);
    }
}

// The minor offset at step i of a line (num = i d, steps > 0): the
// nearest, an exact half up (half_up, along x) or down (along y).
int rl_line_minor(int num, int steps, bool half_up)
{
    return floor_div(2 * num + steps - (half_up ? 0 : 1), 2 * steps);
}

// Step i's pixel at (x, y), over dst: the colour c + i cs (exact, as
// soft's stepping), dithered with JBI_RM_DITHER (flat lines too), mask
// checked, blended and masked.
uint line_pixel(uint base, int i, int x, int y, uint dst)
{
    uint mode = staging[base + 1u];
    int ch[3];

    if ((mode & RM_CHECK_MASK) != 0u && (dst & 0x8000u) != 0u)
        return dst;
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

// A line: one pixel a step, step i at major coordinate a + sgn i, so a
// pixel's step is fixed by its major coordinate; drawn if its minor
// coordinate is the step's and it is in the bounds. Along x, each of the
// eight columns has its own step; along y, row y has one.
void draw_line(uint base, int y, int x0, inout uint px[8])
{
    if (y < rec_int(base, 3u) || y > rec_int(base, 5u))
        return;
    int xl = max(rec_int(base, 2u), x0), xr = min(rec_int(base, 4u) + 1, x0 + 8);
    int ax = rec_int(base, 34u), ay = rec_int(base, 35u);
    int dx = rec_int(base, 36u), dy = rec_int(base, 37u);
    int steps = rec_int(base, 38u), sgn = rec_int(base, 40u);

    if (rec_int(base, 39u) != 0) { // along x: steps > 0
        for (int x = xl; x < xr; ++x) {
            int i = sgn * (x - ax);

            if (i >= 0 && i <= steps && ay + rl_line_minor(i * dy, steps, true) == y)
                px[x - x0] = line_pixel(base, i, x, y, px[x - x0]);
        }
        return;
    }
    // along y, or one pixel (steps 0)
    int i = steps > 0 ? sgn * (y - ay) : 0;
    int x = steps > 0 ? ax + rl_line_minor(i * dx, steps, false) : ax;

    if (i >= 0 && i <= steps && (steps > 0 || y == ay) && x >= xl && x < xr)
        px[x - x0] = line_pixel(base, i, x, y, px[x - x0]);
}
