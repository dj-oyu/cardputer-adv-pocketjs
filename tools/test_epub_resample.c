#include "epub_resample.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>

enum { SOURCE = 64, TILE = 16, SIDE = 96 };

static unsigned next_row;
static uint16_t rendered[SIDE][SIDE];

static uint8_t sample(unsigned x, unsigned y, unsigned channel) {
    return (uint8_t)(x * 71 + y * 57 + channel * (29 + 13 * x + 7 * y));
}

static uint16_t rgb565(const unsigned rgb[3]) {
    return ((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3);
}

static bool line_out(void *context, unsigned y, const uint16_t *pixels) {
    const unsigned width = *(const unsigned *)context;
    assert(y == next_row++ && y < SIDE && width < SIDE);
    for (unsigned x = 0; x < width; x++) rendered[y][x] = pixels[x];
    return true;
}

static unsigned overlap(unsigned l0, unsigned r0, unsigned l1, unsigned r1) {
    const unsigned l = l0 > l1 ? l0 : l1;
    const unsigned r = r0 < r1 ? r0 : r1;
    return r > l ? r - l : 0;
}

static uint16_t reference(unsigned sw, unsigned sh, unsigned dw, unsigned dh,
                          unsigned dx, unsigned dy, bool area) {
    unsigned rgb[3] = {0};
    if (area) {
        for (unsigned sy = 0; sy < sh; sy++) {
            unsigned rows = overlap(sy * dh, (sy + 1) * dh, dy * sh, (dy + 1) * sh);
            for (unsigned sx = 0; sx < sw; sx++) {
                unsigned cols = overlap(sx * dw, (sx + 1) * dw, dx * sw, (dx + 1) * sw);
                for (unsigned c = 0; c < 3; c++) rgb[c] += sample(sx, sy, c) * rows * cols;
            }
        }
        for (unsigned c = 0; c < 3; c++) rgb[c] = (rgb[c] + sw * sh / 2) / (sw * sh);
    } else {
        for (unsigned c = 0; c < 3; c++) rgb[c] = sample(dx * sw / dw, dy * sh / dh, c);
    }
    return rgb565(rgb);
}

static void check(unsigned sw, unsigned sh, unsigned dw, unsigned dh,
                  unsigned tile_height, unsigned tile_width, bool area) {
    assert(sw <= SOURCE && sh <= SOURCE && tile_width <= SOURCE && tile_height <= TILE);
    epub_resample_t *scale = epub_resample_open(sw, sh, dw, dh, tile_height, area, line_out, &dw);
    assert(scale);
    next_row = 0;
    for (unsigned y = 0; y < sh; y += tile_height) {
        const unsigned h = sh - y < tile_height ? sh - y : tile_height;
        for (unsigned x = 0; x < sw; x += tile_width) {
            const unsigned w = sw - x < tile_width ? sw - x : tile_width;
            uint8_t tile[SOURCE * TILE * 3];
            for (unsigned yy = 0; yy < h; yy++) {
                for (unsigned xx = 0; xx < w; xx++) {
                    for (unsigned c = 0; c < 3; c++)
                        tile[(yy * w + xx) * 3 + c] = sample(x + xx, y + yy, c);
                }
            }
            assert(epub_resample_tile(scale, x, y, w, h, tile));
        }
    }
    assert(next_row == dh && epub_resample_done(scale));
    for (unsigned y = 0; y < dh; y++)
        for (unsigned x = 0; x < dw; x++)
            assert(rendered[y][x] == reference(sw, sh, dw, dh, x, y, area));
    epub_resample_close(scale);
}

int main(void) {
    check(1, 1, 1, 1, 1, 1, true);
    check(64, 64, 16, 16, 16, 16, true);
    check(47, 61, 13, 19, 16, 16, true);
    check(47, 61, 39, 57, 8, 16, true);
    check(47, 61, 39, 57, 1, 9, true);
    check(47, 61, 13, 19, 1, 47, true);
    check(47, 61, 39, 57, 8, 47, true);
    check(47, 61, 1, 1, 8, 8, true);
    check(47, 61, 47, 61, 16, 8, true);
    check(61, 47, 13, 19, 2, 2, false);
    check(13, 7, 80, 81, 2, 1, false);
    check(1, 1, 51, 55, 1, 1, false);
    puts("EPUB resampling matches independent RGB565 reference");
    return 0;
}
