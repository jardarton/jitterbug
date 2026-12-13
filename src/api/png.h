/*
 * PNG files (png.c; include/jitterbug.h, Output: jb_png_write,
 * jb_frame_save_png): a self-contained encoder, no third-party code.
 *
 * The file: the signature, IHDR (8 bits a channel, RGB or RGBA, no
 * interlace), the image data in IDAT chunks of at most 64 KB each, and
 * IEND; nothing else (no time, no text), so the bytes depend on the
 * pixels, the size and the channels alone. Every row is filter 0 (None).
 * The data is one zlib stream (CMF 78h, FLG 01h) holding one deflate block
 * with the fixed Huffman codes, its matches found greedily at each
 * position among three candidates: a pixel back, a row back, and the last
 * position with the same three bytes (a 32768-entry hash table of
 * positions, no chains), the longest taken (the nearest on a tie), up to
 * 258 bytes and 32768 back; then Adler-32. Chunks end in their CRC-32.
 * Integer arithmetic alone, in a fixed order: the same bytes on every
 * platform, compiler and thread count for the same pixels.
 */
#ifndef JBI_API_PNG_H
#define JBI_API_PNG_H

#include <stddef.h>
#include <stdint.h>

#include "core/alloc.h"

/* Where the bytes go: 1 when all n were taken, 0 on a failure (nothing
   more is sent after one). */
typedef int (*jbi_png_sink)(void *user, const void *data, size_t n);

/* An encoder for images up to width pixels wide (1..JBI_PNG_MAX), its
   working memory from al (NULL: the C library's), or NULL without
   memory. */
struct jbi_png;
enum { JBI_PNG_MAX = 65535 };
struct jbi_png *jbi_png_new(const jbi_allocator *al, int width);
void jbi_png_free(const jbi_allocator *al, struct jbi_png *p);

/* The PNG of width x height pixels rgba (4 bytes a pixel, R G B A, rows
   top to bottom with no padding; width at most the encoder's), RGBA with
   alpha not 0, else RGB (A not read), into sink: 1 when every byte was
   taken, 0 when the sink failed. */
int jbi_png_encode(struct jbi_png *p, const uint8_t *rgba, int width, int height, int alpha,
                   jbi_png_sink sink, void *user);

#endif
