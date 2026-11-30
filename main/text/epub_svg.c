#include "epub_raster.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <setjmp.h>

enum {
    SVG_LIMIT = 48 * 1024, SVG_WORK_LIMIT = 64 * 1024,
    SVG_STRIP_ROWS = 8, SVG_MAX_SIDE = 4096
};

// NanoSVG is called by the reader's UI task. Its allocator can abort a
// document on memory pressure, including inside realloc-heavy paths.
typedef union svg_allocation svg_allocation;
union svg_allocation {
    max_align_t alignment;
    struct {
        svg_allocation *before, *after;
        size_t size;
    } link;
};
static svg_allocation *svg_head;
static size_t svg_used;
static jmp_buf svg_abort;

static void *svg_resize(void *ptr, size_t bytes) {
    svg_allocation *old = ptr ? (svg_allocation *)ptr - 1 : NULL;
    const size_t old_size = old ? old->link.size : 0;
    if (bytes > SVG_WORK_LIMIT - (svg_used - old_size)) longjmp(svg_abort, 1);
    svg_allocation *before = old ? old->link.before : NULL;
    svg_allocation *after = old ? old->link.after : svg_head;
    svg_allocation *block = realloc(old, sizeof(*block) + bytes);
    if (!block) longjmp(svg_abort, 1);
    block->link.before = before;
    block->link.after = after;
    block->link.size = bytes;
    if (before) before->link.after = block;
    else svg_head = block;
    if (after) after->link.before = block;
    svg_used = svg_used - old_size + bytes;
    return block + 1;
}

static void *svg_allocate(size_t bytes) {
    return svg_resize(NULL, bytes);
}

static void svg_free(void *ptr) {
    if (!ptr) return;
    svg_allocation *block = (svg_allocation *)ptr - 1;
    if (block->link.before) block->link.before->link.after = block->link.after;
    else svg_head = block->link.after;
    if (block->link.after) block->link.after->link.before = block->link.before;
    svg_used -= block->link.size;
    free(block);
}

#define malloc svg_allocate
#define realloc svg_resize
#define free svg_free
// NanoSVG upstream snapshot 239e102ec2c691f2902e20ace2ed36ee4a35cfe6.
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "../../third_party/nanosvg/nanosvg.h"
#include "../../third_party/nanosvg/nanosvgrast.h"
#pragma GCC diagnostic pop
#undef malloc
#undef realloc
#undef free

static pjpg_status raster_svg(char *document, const pjpg_crop *crop, pjpg_tile_fn tile,
                              void *output, pjpg_info *info, unsigned *decoded) {
    static const uint8_t paper[] = {242,234,213};
    NSVGimage *image = nsvgParse(document, "px", 96);
    if (!image || !image->shapes ||
        !(image->width > 0 && image->width <= SVG_MAX_SIDE &&
          image->height > 0 && image->height <= SVG_MAX_SIDE)) return PJPG_UNSUPPORTED;
    const unsigned width = (unsigned)ceilf(image->width), height = (unsigned)ceilf(image->height);
    info->width = width;
    info->height = height;
    if (!tile) return PJPG_OK;
    float scale = 1;
    pjpg_crop view = crop ? *crop : (pjpg_crop){0, 0, width, height};
    if (view.x >= width || view.y >= height || !view.width || !view.height) return PJPG_INVALID;
    if (view.width > width - view.x) view.width = width - view.x;
    if (view.height > height - view.y) view.height = height - view.y;
    if (!crop) {
        scale = fminf(1, fminf(160.0f / image->width, 120.0f / image->height));
        view.width = (unsigned)ceilf(image->width * scale);
        view.height = (unsigned)ceilf(image->height * scale);
    }

    info->preview_width = view.width;
    info->preview_height = view.height;
    NSVGrasterizer *rasterizer = nsvgCreateRasterizer();
    if (!rasterizer) return PJPG_ABORTED;
    uint8_t *strip = svg_allocate(view.width * SVG_STRIP_ROWS * 4);
    for (unsigned y = 0; y < view.height; y += SVG_STRIP_ROWS) {
        unsigned rows = view.height - y;
        if (rows > SVG_STRIP_ROWS) rows = SVG_STRIP_ROWS;
        nsvgRasterize(rasterizer, image, -(float)view.x, -(float)(view.y + y),
                      scale, strip, (int)view.width, (int)rows, (int)view.width * 4);
        for (unsigned i = 0; i < view.width * rows; i++) {
            unsigned alpha = strip[4 * i + 3];
            for (unsigned c = 0; c < 3; c++)
                strip[3 * i + c] = (uint8_t)((strip[4 * i + c] * alpha +
                                            paper[c] * (255 - alpha) + 127) / 255);
        }
        if (!tile(output, 0, y, view.width, rows, strip)) return PJPG_ABORTED;
        if (decoded) *decoded += rows;
    }
    return PJPG_OK;
}

static pjpg_status svg_with_recovery(char *document, const pjpg_crop *crop, pjpg_tile_fn tile,
                                     void *output, pjpg_info *info, unsigned *decoded) {
    pjpg_status result;
    if (setjmp(svg_abort)) result = PJPG_ABORTED;
    else result = raster_svg(document, crop, tile, output, info, decoded);
    while (svg_head) svg_free(svg_head + 1);
    return result;
}

pjpg_status epub_svg_decode(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                            pjpg_tile_fn tile, void *output, pjpg_info *info,
                            unsigned *decoded) {
    *info = (pjpg_info){0};
    if (decoded) *decoded = 0;
    char *document = NULL;
    size_t len = 0, cap = 0;
    for (;;) {
        if (len == cap) {
            if (cap == SVG_LIMIT) {
                uint8_t extra;
                if (!read(source, &extra, 1)) break;
                free(document);
                return PJPG_UNSUPPORTED;
            }
            cap = cap ? cap * 2 : 1024;
            if (cap > SVG_LIMIT) cap = SVG_LIMIT;
            char *next = realloc(document, cap + 1);
            if (!next) {
                free(document);
                return PJPG_ABORTED;
            }
            document = next;
        }
        size_t got = read(source, (uint8_t *)document + len, cap - len);
        if (!got) break;
        len += got;
    }
    document[len] = 0;
    info->consumed_bytes = len;
    pjpg_status result = svg_with_recovery(document, crop, tile, output, info, decoded);
    free(document);
    return result;
}
