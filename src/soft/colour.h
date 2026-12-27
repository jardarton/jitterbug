/* BGR555 colour arithmetic shared by the eight- and 32-pixel paths.
   Included once per width in vspan.c. */
#ifdef COLOUR_512
#define TARGET WIDE
#define V __m512i
#define FN(x) wide_##x
#define ADD _mm512_add_epi16
#define ADDSAT _mm512_adds_epu16
#define SUB _mm512_sub_epi16
#define SUBSAT _mm512_subs_epu16
#define MUL _mm512_mullo_epi16
#define MIN _mm512_min_epi16
#define AND _mm512_and_si512
#define OR _mm512_or_si512
#define XOR _mm512_xor_si512
#define SHR _mm512_srli_epi16
#define SHL _mm512_slli_epi16
#define SET1(x) _mm512_set1_epi16((short)(x))
#else
#define TARGET
#define V jbi_v16
#define FN(x) x
#define ADD jbi_v16_add
#define ADDSAT jbi_v16_addsat
#define SUB jbi_v16_sub
#define SUBSAT jbi_v16_subsat
#define MUL jbi_v16_mul
#define MIN jbi_v16_min
#define AND jbi_v16_and
#define OR jbi_v16_or
#define XOR jbi_v16_xor
#define SHR jbi_v16_shr
#define SHL jbi_v16_shl
#define SET1 jbi_v16_set1
#endif

/* jbi_blend on a block of pixels at once, the channels left in their places:
   back and fore have bit 15 clear. */
static TARGET JBI_ALWAYS_INLINE V FN(vblend)(V back, V fore, int mode)
{
    V x, sum, carry;

    if (mode == 0) { /* (b + f) >> 1 = (b & f) + ((b ^ f) >> 1) in each */
        x = AND(XOR(back, fore), SET1(0x7bde));
        return ADD(AND(back, fore), SHR(x, 1));
    }
    if (mode == 2) {
        const V r = SET1(0x001f), g = SET1(0x03e0), b = SET1(0x7c00);

        return OR(OR(SUBSAT(AND(back, r), AND(fore, r)), SUBSAT(AND(back, g), AND(fore, g))),
                  SUBSAT(AND(back, b), AND(fore, b)));
    }
    if (mode != 1)
        fore = AND(SHR(fore, 2), SET1(0x1ce7));
    /* The bits carried out of each channel (5, 10 and 15) come off the sum
       and fill the channel below them. */
    sum = ADD(back, fore);
    x = AND(XOR(back, fore), SET1(0x0421));
    carry = AND(SUB(sum, x), SET1(0x8420));
    return OR(SUB(sum, carry), SUB(carry, SHR(carry, 5)));
}

/* One channel, 0..31: texel channel t (untextured: unused) and colour c
   (0..255) modulated and dithered as the scalar loops do. */
static TARGET JBI_ALWAYS_INLINE V FN(channel)(V t, V c, V dither, const int textured,
                                              const int dithered)
{
    if (textured)
        c = MUL(t, c);
    if (dithered) {
        /* Place the channel's maximum at 65535. The unsigned
           saturating add clips at the top, and subtracting the
           bias clips at zero. Fold the bias into the dither shared
           by all three channels. For modulation keep four extra
           bits until the final shift, scaling the dither with them. */
        V bias = SET1(textured ? 0xf000 : 0xff00);
        V d = ADD(bias, textured ? SHL(dither, 4) : dither);

        c = SUBSAT(ADDSAT(c, d), bias);
        return textured ? SHR(c, 7) : SHR(c, 3);
    }
    return textured ? MIN(SHR(c, 7), SET1(31)) : SHR(c, 3);
}

/* The low 15 bits before blending and masking. */
static TARGET JBI_ALWAYS_INLINE V FN(colour)(V t, V cr, V cg, V cb, V dither, const int textured,
                                             const int raw, const int dithered)
{
    const V m31 = SET1(31);

    if (raw)
        return AND(t, SET1(0x7fff));
    cr = FN(channel)(AND(t, m31), cr, dither, textured, dithered);
    cg = FN(channel)(AND(SHR(t, 5), m31), cg, dither, textured, dithered);
    cb = FN(channel)(AND(SHR(t, 10), m31), cb, dither, textured, dithered);
    return OR(cr, OR(SHL(cg, 5), SHL(cb, 10)));
}

#undef TARGET
#undef V
#undef FN
#undef ADD
#undef ADDSAT
#undef SUB
#undef SUBSAT
#undef MUL
#undef MIN
#undef AND
#undef OR
#undef XOR
#undef SHR
#undef SHL
#undef SET1
