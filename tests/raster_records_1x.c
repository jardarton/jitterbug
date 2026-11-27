/* The 1x pass with its per-pixel hook (raster_records.h). */
#include "raster_records.h"

#define JBI_RASTER_PIXEL(x, y, r, g, b, u, v) records_pixel(x, y, r, g, b, u, v)
#define jbi_raster_prim jbi_raster_prim_hooked
#define jbi_dither_matrix jbi_dither_matrix_hooked
#include "soft/raster.c"
