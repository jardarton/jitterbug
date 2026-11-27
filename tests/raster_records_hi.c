/* The scaled pass with its per-pixel hook (raster_records.h). */
#include "raster_records.h"

#define JBI_HIRES_PIXEL(x, y, r, g, b, u, v) records_pixel(x, y, r, g, b, u, v)
#define jbi_raster_prim_hires jbi_raster_prim_hires_hooked
#include "soft/raster_hires.c"
