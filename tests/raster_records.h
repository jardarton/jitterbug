/*
 * raster_records: the rasterisers compiled again with their per-pixel test
 * hooks (raster_records_1x.c, raster_records_hi.c), which report every
 * covered pixel of a triangle and its values to records_pixel
 * (raster_records.c).
 */
#ifndef JBT_RASTER_RECORDS_H
#define JBT_RASTER_RECORDS_H

#include <stdint.h>

#include "soft/raster.h"

void records_pixel(int x, int y, int64_t r, int64_t g, int64_t b, int64_t u, int64_t v);
void jbi_raster_prim_hooked(const jbi_prim *p, const jbi_rows *rows, const jbi_target *t);
void jbi_raster_prim_hires_hooked(const jbi_prim *p, const jbi_rows *rows, const jbi_hires *h);

#endif
