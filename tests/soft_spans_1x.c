/* The 1x pass with its scalar loops alone (soft_spans.c). */
#define JBI_SPAN_SCALAR
#define jbi_raster_prim jbi_raster_prim_scalar
#define jbi_dither_matrix jbi_dither_matrix_scalar
#include "soft/raster.c"
