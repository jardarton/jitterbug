/*
 * Reuse unchanged bins in a repeated, cleared display area. A matching
 * first fill fixes both colour and depth independently of old pixels.
 * For a full bin inside the fill, every contributing record must match
 * the earlier record at the same position, byte for byte. Equal records
 * have identical bins. Thus the new bin's list is a subsequence of the
 * previous one. Equal counts prove it is the entire list, in order.
 * Finally, no intervening write may have changed the destination.
 */
#include <string.h>

#include "raster/setup.h"
#include "vk/vk_state.h"

/* A bin id is (row << 8) | column. At 1x at most 16 rows of the
   count allocation can be used. Keep two pictures (double buffering)
   in the rest. Each has a byte count per bin followed by a bounded
   prefix of packed records. Later or larger records always redraw
   their bins. All of this storage already exists for binning. */
enum {
    OFFSET = (JBI_VRAM_H / 32) * JBI_VK_BIN_COLS,
    WORDS = 128,
    RECORDS = 48,
    PICTURE_WORDS = JBI_VK_BINS / 4 + RECORDS * WORDS
};
_Static_assert(OFFSET + 2 * PICTURE_WORDS <= JBI_VK_BINS, "unused 1x bin counts");

/* An ordinary draw queue calls this once after drawing. The newly
   recorded picture already includes these writes. Other writes,
   including transfers and feedback, affect both pictures. */
void jbi_vk_reuse_changed(jbi_vk *s, const jbi_tiles *writes)
{
    jbi_vk_reuse *cache = &s->reuse;

    for (int i = 0; i < 2; ++i) {
        jbi_vk_picture *p = cache->picture + i;

        if (p->valid && cache->recording != i + 1)
            for (int r = 0; r < JBI_TILE_ROWS; ++r)
                p->changed.row[r] |= writes->row[r];
    }
    cache->recording = 0;
}

static int remember(uint32_t *old, const uint32_t *rec, uint32_t size, int hit)
{
    /* An equal texture address need not contain the same data. */
    if (size >= WORDS || (rec[0] != JBI_PRIM_FILL && rec[offsetof(jbi_rec_draw, depth) / 4] != 0)) {
        old[0] = 0;
        return 0;
    }
    if (hit && old[0] == size && !memcmp(old + 1, rec, (size_t)size * 4))
        return 1;
    old[0] = size;
    memcpy(old + 1, rec, (size_t)size * 4);
    return 0;
}

/* Move the reusable bins to the end of used. The caller retains
   their counts for assigning list storage, then drops them all. */
uint32_t jbi_vk_reuse_bins(jbi_vk *s, uint32_t *count, uint16_t *used, uint32_t nheads)
{
    jbi_vk_reuse *cache = &s->reuse;
    jbi_fill_rec fill;
    int n = s->scale;

    memcpy(&fill, s->recs, sizeof fill);
    if (fill.n != n || fill.x < 0 || fill.y < 0 || fill.x > JBI_VRAM_W - fill.w ||
        fill.y > JBI_VRAM_H - fill.h)
        return nheads;
    int x = fill.x, y = fill.y;
    int right = x + fill.w, bottom = y + fill.h;
    int x0 = (x * n + 31) >> 5, x1 = (right * n) >> 5;
    int y0 = (y * n + 31) >> 5, y1 = (bottom * n) >> 5;
    int slot = cache->victim, hit = 0;
    uint32_t draw = nheads;

    if (x0 >= x1 || y0 >= y1)
        return draw;
    for (int i = 0; i < 2; ++i) {
        const jbi_vk_picture *p = cache->picture + i;

        if (p->valid && p->x == x && p->y == y) {
            slot = i;
            hit = 1;
            break;
        }
    }
    jbi_vk_picture *p = cache->picture + slot;
    uint32_t *space = s->bin_count + OFFSET + slot * PICTURE_WORDS;
    unsigned char *prev = (unsigned char *)space;
    uint32_t *records = space + JBI_VK_BINS / 4;

    for (int k = 0; k < s->nrecs; ++k) {
        uint32_t at = s->rec_at[k];

        if (k < RECORDS && remember(records + k * WORDS, s->recs + at, s->rec_at[k + 1] - at, hit))
            continue;
        for (uint32_t j = s->bin_ent_at[k]; j < s->bin_ent_at[k + 1]; ++j)
            prev[s->bin_ents[j]] = 0;
    }
    for (int k = s->nrecs; k < RECORDS; ++k)
        records[k * WORDS] = 0;
    for (uint32_t i = 0; i < draw;) {
        uint16_t b = used[i];
        int col = b & 255, row = b >> 8;

        if (col < x0 || col >= x1 || row < y0 || row >= y1) {
            prev[b] = 0;
            ++i;
            continue;
        }
        /* Each 32-pixel bin belongs to one 32n-pixel hazard tile. */
        int same = prev[b] == count[b] && !(p->changed.row[row / n] & (1u << (col / n)));

        prev[b] = count[b] <= UINT8_MAX ? (unsigned char)count[b] : 0;
        if (same) {
            used[i] = used[--draw];
            used[draw] = b;
        } else
            ++i;
    }
    memset(&p->changed, 0, sizeof p->changed);
    p->valid = 1;
    p->x = x;
    p->y = y;
    cache->victim = 1 - slot;
    cache->recording = slot + 1;
    return draw;
}
