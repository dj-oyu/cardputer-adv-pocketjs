#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct epub_resample epub_resample_t;
typedef bool (*epub_image_line_fn)(void *context, unsigned row, const uint16_t *rgb565);

// Input tiles arrive in rows, left to right. Output rows are in display order.
epub_resample_t *epub_resample_open(unsigned sw, unsigned sh, unsigned dw, unsigned dh,
                                     unsigned tile_rows, bool area,
                                     epub_image_line_fn line, void *context);
int epub_resample_tile(void *context, unsigned x, unsigned y, unsigned w, unsigned h,
                       const uint8_t *rgb);
bool epub_resample_done(const epub_resample_t *scale);
void epub_resample_close(epub_resample_t *scale);

// Used in the opt-in JPEG diagnostic build.
typedef enum {
    EPUB_RESAMPLE_PIE, EPUB_RESAMPLE_SCALAR, EPUB_RESAMPLE_REFERENCE,
    EPUB_RESAMPLE_MODE_COUNT
} epub_resample_mode_t;
typedef struct {
    uint32_t cycles, pie_spans;
} epub_resample_stats_t;
void epub_resample_set_mode(epub_resample_t *scale, epub_resample_mode_t mode);
epub_resample_stats_t epub_resample_stats(const epub_resample_t *scale);
