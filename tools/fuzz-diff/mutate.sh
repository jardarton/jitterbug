#!/bin/sh
# The check's self-test (docs/testing.md, "Self-tests and what
# `checks.fuzz-diff` runs"): applies one
# deliberate bug to a copy of the library's source, for a build that the
# strict and bounded modes must then fail. Never applied to the tree that
# ships; the flake's fuzz-diff check copies the tree first.
#   tools/fuzz-diff/mutate.sh ROOT NAME
# ROOT a copy of the repository; NAME one of:
#   line-clip   a dithered line loses its pixels in the drawing area's first
#               column (jbi_rec_line's bounds, which clip it)
#   gouraud-tex a Gouraud textured triangle whose colours vary blends B - F
#               whatever its mode (draw_tri)
#   uv-varies   a textured triangle whose texture coordinates vary blends
#               B - F whatever its mode (jbi_rec_tri, from the vertices'
#               u and v, so perspective triangles too)
#   avg-up      blend mode 0 rounds up: (B + F + 1) / 2 (jbi_blend)
#   outside-right
#               a polygon clipped at the drawing area's right edge also
#               writes the pixel just right of it on its first row drawn
#               (tri_rows). That row is the record's y0, the triangle's top
#               row cut to the clip, as before; and a row's right end only
#               passes the bounds' x1 when x1 is the clip's (the bounds are
#               the vertices' box in the clip), so the bug is the same.
#   stray-above a rectangle clipped at the drawing area's top edge also
#               writes its first column's pixel in the row above the area
#               (draw_rect)
#   near-drop   a Gouraud textured triangle whose colours vary leaves out
#               every pixel whose 5-bit channels are each within one step
#               of the destination's, the colour bits not equal, the mask
#               bit not looked at (span_impl)
#   prelude-stray
#               a black fill of 1008 x 256 at (0,0), the first of the
#               prelude's four, also writes (1008,0), which the second
#               erases (jbi_fill)
#   read-last   the last word of every VRAM-to-CPU transfer has its lowest
#               bit flipped (GPUREAD)
#   mask-through
#               a Gouraud polygon whose colours vary ignores the mask check
#               (draw_tri)
# Fails when the text it replaces is not found exactly once.
set -eu
root=$1
name=$2
sub() { # FILE OLD NEW
    n=$(grep -cF -- "$2" "$root/$1" || true)
    [ "$n" = 1 ] || { echo "mutate.sh: $name: '$2' found $n times in $1" >&2; exit 1; }
    awk -v old="$2" -v new="$3" '{ i = index($0, old); if (i) $0 = substr($0, 1, i - 1) new substr($0, i + length(old)); print }' \
        "$root/$1" > "$root/$1.mut"
    mv "$root/$1.mut" "$root/$1"
}
case $name in
line-clip)
    sub src/raster/setup.c "    x0 = x0 < p->clip_x0 ? p->clip_x0 : x0;" \
        "    x0 = x0 < p->clip_x0 + (p->dither && ps->dither) ? p->clip_x0 + (p->dither && ps->dither) : x0;" ;;
gouraud-tex)
    sub src/soft/raster.c "    s.semi_mode = r->d.semi_mode;" \
        "    s.semi_mode = t.textured && t.gouraud ? 2 : r->d.semi_mode;" ;;
uv-varies)
    sub src/raster/setup.c "    /* The affine values: interpolated colours, and texture coordinates" \
        "    if (textured && (v[0].u != v[1].u || v[0].u != v[2].u || v[0].v != v[1].v || v[0].v != v[2].v)) r->d.semi_mode = 2; /* The affine values: interpolated colours, and texture coordinates" ;;
avg-up)
    sub src/soft/raster.h "        r = (br + r) >> 1;" "        r = (br + r + 1) >> 1;"
    sub src/soft/raster.h "        g = (bg + g) >> 1;" "        g = (bg + g + 1) >> 1;"
    sub src/soft/raster.h "        b = (bb + b) >> 1;" "        b = (bb + b + 1) >> 1;" ;;
outside-right)
    sub src/soft/raster.c "            xr = r->d.x1 + 1;" \
        "            xr = r->d.x1 + 1 + (y == r->d.y0 && r->d.x1 < 1023);" ;;
stray-above)
    sub src/soft/raster.c "    for (py = y0; py < y1; ++py) {" \
        "    if (rc->oy < y0 && y0 > 0) VROW(vram, y0 - 1)[x0] = (uint16_t)flat; for (py = y0; py < y1; ++py) {" ;;
near-drop)
    sub src/soft/raster.c "        *dst = (uint16_t)(out | stp | s->set_mask);" \
        "        { int ndr = (int)(out & 31) - (int)(*dst & 31), ndg = (int)((out >> 5) & 31) - (int)((*dst >> 5) & 31), ndb = (int)((out >> 10) & 31) - (int)((*dst >> 10) & 31); if (depth && gouraud && (out & 0x7fffu) != (*dst & 0x7fffu) && ndr >= -1 && ndr <= 1 && ndg >= -1 && ndg <= 1 && ndb >= -1 && ndb <= 1) goto next; } *dst = (uint16_t)(out | stp | s->set_mask);" ;;
prelude-stray)
    sub src/core/gp0.c "    ctx->backend->fill(ctx->backend, fx, fy, fw, fh, color);" \
        "    ctx->backend->fill(ctx->backend, fx, fy, fw, fh, color); if (fx == 0 && fy == 0 && fw == 1008 && fh == 256 && rgb24 == 0) ctx->backend->fill(ctx->backend, 1008, 0, 1, 1, 0x1234);" ;;
read-last)
    sub src/api/stream.c "        a->latch = v;" \
        "        if (a->rd_next == a->rd_count) v ^= 1u; a->latch = v;" ;;
mask-through)
    sub src/soft/raster.c "    s.check_mask = (r->d.mode & JBI_RM_CHECK_MASK) != 0;" \
        "    s.check_mask = t.gouraud ? 0 : (r->d.mode & JBI_RM_CHECK_MASK) != 0;" ;;
*)
    echo "mutate.sh: unknown mutation $name" >&2
    exit 1 ;;
esac
