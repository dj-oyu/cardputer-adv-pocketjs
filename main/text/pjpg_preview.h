#pragma once

#include <stddef.h>
#include <stdint.h>

/* First-scan preview for 8-bit Huffman SOF2 JPEG with an interleaved DC scan.
 * Input is sequential. Output is RGB888, one MCU tile at a time, at 1/8 scale.
 * Returning zero from tile aborts. The bytes in a tile are transient. */
typedef size_t (*pjpg_read_fn)(void *context, uint8_t *out, size_t size);
typedef int (*pjpg_tile_fn)(void *context, unsigned x, unsigned y,
                            unsigned width, unsigned height, const uint8_t *rgb);

typedef struct {
    unsigned width, height, preview_width, preview_height;
    size_t consumed_bytes, decoder_buffers;
} pjpg_info;

typedef enum {
    PJPG_OK, PJPG_INVALID, PJPG_UNSUPPORTED, PJPG_ABORTED
} pjpg_status;

pjpg_status pjpg_dc_preview(pjpg_read_fn read, void *source,
                            pjpg_tile_fn tile, void *output, pjpg_info *info);
