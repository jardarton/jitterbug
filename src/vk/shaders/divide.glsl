// Exact division from float estimates, for draw.comp (scaled.glsl's
// hedge, hline_nearest and hline_colour; persp.glsl's persp_recip) and
// for tests/vk_persp.comp, which runs floor_div_est at its edges. Included
// after wide.glsl.

// floor(num / d) for an int64 num, 0 < d < 2^31, with r the remainder, in
// [0, d), from f, an estimate of num / d within 1 of it, where both the
// quotient and floor(f) are within int (the one-unit bound alone is not
// enough: a quotient of INT_MAX with f = 2^31 meets it, and f's conversion
// is then undefined; every caller's quotient and estimate are far inside
// int): q = floor(f) is the floor or one either side of it, and
// the exact remainder num - q d (int64) says which, moved into [0, d) by
// one d at most. No 64-bit division, which the device makes a long
// sequence of 32-bit steps (wide.glsl's jbi_w_floordiv64), on the scaled
// pass's per-row and per-pixel paths (hedge, hline_nearest,
// hline_colour) and at the perspective-correct values' points
// (persp_recip).
//
// Each caller's f is a precise float, so the device evaluates it as
// written (SPIR-V NoContraction on every multiply, add and divide that
// makes it: no fused or rearranged steps), from int32 factors exact as
// floats (under 2^24) or, where not, converted within 1 ULP. Vulkan fixes
// no rounding mode without float controls, which these shaders do not ask
// for, so each conversion, multiply and add is taken within 1 ULP of its
// value (under 2^-23 of it, rounded to nearest or not), and the division
// within 2.5 ULP (Vulkan's precision for OpFDiv). Every value on the way
// is an integer, or a quotient of integers with a divisor under 2^31, so
// normal or zero, and flushing denormals changes nothing. Each caller
// bounds its own estimate's error (all under 0.3) from its operands'
// ranges at 8x. (A loop moving r a d at a time would hold for any f, but
// makes lavapipe's line fuzz a hundred times slower, though it never runs
// more than once.)
int floor_div_est(int64_t num, int d, float f, out int64_t r)
{
    int q = int(floor(f));

    r = jbi_w_subw64(num, jbi_w_mulw64(jbi_w_from32(q), jbi_w_from32(d)));
    if (r < jbi_w_from32(0)) {
        --q;
        r = jbi_w_addw64(r, jbi_w_from32(d));
    } else if (r >= jbi_w_from32(d)) {
        ++q;
        r = jbi_w_subw64(r, jbi_w_from32(d));
    }
    return q;
}
