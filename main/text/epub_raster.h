#pragma once
#include "pjpg_preview.h"

typedef enum {
    EPUB_RASTER_NONE, EPUB_RASTER_PROGRESSIVE, EPUB_RASTER_BASELINE,
    EPUB_RASTER_PNG, EPUB_RASTER_SVG, EPUB_RASTER_BASELINE_GRAY
} epub_raster_t;

pjpg_status epub_baseline_decode(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                                 pjpg_tile_fn tile, void *output, pjpg_info *info,
                                 unsigned *decoded);
// ROM downsampling by 1 << shift. Crop coordinates are in the reduced image.
pjpg_status epub_baseline_reduced(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                                  unsigned shift, pjpg_tile_fn tile, void *output,
                                  pjpg_info *info, unsigned *decoded);

pjpg_status epub_png_decode(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                            pjpg_tile_fn tile, void *output, pjpg_info *info,
                            unsigned *decoded);
pjpg_status epub_svg_decode(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                            pjpg_tile_fn tile, void *output, pjpg_info *info,
                            unsigned *decoded);

pjpg_status epub_gray_baseline(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                                pjpg_tile_fn tile, void *output, pjpg_info *info,
                                unsigned *decoded);
