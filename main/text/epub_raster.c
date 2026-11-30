#include "epub_raster.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "rom/tjpgd.h"

typedef struct {
    pjpg_read_fn read;
    pjpg_tile_fn tile;
    void *source, *output;
    pjpg_crop crop;
    size_t consumed;
    unsigned blocks;
    bool finished, failed;
} jpeg_stream_t;

static UINT jpeg_input(JDEC *decoder, BYTE *out, UINT amount) {
    jpeg_stream_t *stream = decoder->device;
    size_t got = stream->read(stream->source, out, amount);
    if (got > amount) return 0;
    stream->consumed += got;
    return (UINT)got;
}

static UINT jpeg_output(JDEC *decoder, void *bitmap, JRECT *rect) {
    jpeg_stream_t *stream = decoder->device;
    unsigned x = rect->left, y = rect->top;
    unsigned end_x = rect->right + 1, end_y = rect->bottom + 1;
    unsigned right = stream->crop.x + stream->crop.width;
    unsigned bottom = stream->crop.y + stream->crop.height;
    if (y >= bottom) {
        stream->finished = true;
        return 0;
    }
    stream->blocks++;
    unsigned stride = end_x - x;
    if (end_x <= stream->crop.x || end_y <= stream->crop.y || x >= right) return 1;
    unsigned left = x < stream->crop.x ? stream->crop.x : x;
    unsigned top = y < stream->crop.y ? stream->crop.y : y;
    unsigned width = (end_x < right ? end_x : right) - left;
    unsigned height = (end_y < bottom ? end_y : bottom) - top;
    const uint8_t *src = bitmap;
    uint8_t clipped[16 * 16 * 3];
    if (width != stride || height != end_y - y) {
        if (width > 16 || height > 16) {
            stream->failed = true;
            return 0;
        }
        src += 3 * ((top - y) * stride + left - x);
        for (unsigned row = 0; row < height; row++)
            memcpy(clipped + row * width * 3, src + row * stride * 3, width * 3);
        src = clipped;
    }
    return stream->tile(stream->output, left - stream->crop.x, top - stream->crop.y,
                        width, height, src);
}
#endif

pjpg_status epub_baseline_reduced(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                                  unsigned shift, pjpg_tile_fn tile, void *output,
                                  pjpg_info *info, unsigned *decoded) {
    *info = (pjpg_info){0};
    if (decoded) *decoded = 0;
#ifdef ESP_PLATFORM
    enum { JPEG_WORK_BYTES = 3100 };
    void *work = malloc(JPEG_WORK_BYTES);
    if (!work) return PJPG_ABORTED;
    jpeg_stream_t stream = {.read = read, .source = source, .tile = tile, .output = output};
    JDEC decoder;
    JRESULT result = jd_prepare(&decoder, jpeg_input, work, JPEG_WORK_BYTES, &stream);
    pjpg_status status = PJPG_INVALID;
    if (result == JDR_OK) {
        unsigned scale = crop ? shift : decoder.width >= 8 && decoder.height >= 8 ? 3 : 0;
        unsigned width = decoder.width >> scale, height = decoder.height >> scale;
        info->width = decoder.width;
        info->height = decoder.height;
        info->decoder_buffers = JPEG_WORK_BYTES + sizeof(decoder) + sizeof(stream);
        stream.crop = crop ? *crop : (pjpg_crop){0, 0, width, height};
        if (stream.crop.x < width && stream.crop.y < height && stream.crop.width &&
            stream.crop.height) {
            if (stream.crop.width > width - stream.crop.x) stream.crop.width = width - stream.crop.x;
            if (stream.crop.height > height - stream.crop.y) stream.crop.height = height - stream.crop.y;
            info->preview_width = stream.crop.width;
            info->preview_height = stream.crop.height;
            result = jd_decomp(&decoder, jpeg_output, (BYTE)scale);
            if (result == JDR_OK || stream.finished) status = PJPG_OK;
            else if (result == JDR_INTR && !stream.failed) status = PJPG_ABORTED;
            info->consumed_bytes = stream.consumed;
            if (decoded) *decoded = stream.blocks;
        }
    } else if (result == JDR_FMT2 || result == JDR_FMT3) status = PJPG_UNSUPPORTED;
    free(work);
    return status;
#else
    (void)read;
    (void)source;
    (void)crop;
    (void)shift;
    (void)tile;
    (void)output;
    return PJPG_UNSUPPORTED;
#endif
}

pjpg_status epub_baseline_decode(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                                 pjpg_tile_fn tile, void *output, pjpg_info *info,
                                 unsigned *decoded) {
    return epub_baseline_reduced(read, source, crop, 0, tile, output, info, decoded);
}
