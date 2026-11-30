#include "epub_raster.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "miniz.h"
#else
#include <zlib.h>
#endif

enum {
    PNG_INPUT_BYTES = 512, PNG_WINDOW_BYTES = 32768, PNG_LIMIT = 2 * 1024 * 1024,
    PNG_MAX_WIDTH = 4096, PNG_MAX_PIXELS = 8 * 1024 * 1024,
    PNG_GRAY = 0, PNG_RGB = 2, PNG_INDEX = 3, PNG_GRAY_ALPHA = 4, PNG_RGBA = 6
};

typedef struct {
    pjpg_read_fn read;
    pjpg_tile_fn tile;
    void *source, *output;
    size_t consumed;
    uint32_t left, crc;
    uint8_t type[4], input[PNG_INPUT_BYTES];
    unsigned width, height, depth, channels, color, stride, bpp;
    unsigned palette_size, row, pos, filter, emitted;
    uint16_t transparent[3];
    bool has_transparency;
    uint8_t former[8], palette[256][4];
    uint8_t *line, *rgb;
    pjpg_crop view;
    unsigned out_w, out_h;
} png_t;

static uint32_t big(const uint8_t *p, unsigned bytes) {
    uint32_t v = 0;
    while (bytes--) v = (v << 8) | *p++;
    return v;
}

static uint32_t png_crc(uint32_t crc, const uint8_t *p, size_t n) {
#ifdef ESP_PLATFORM
    return mz_crc32(crc, p, n);
#else
    return crc32(crc, p, n);
#endif
}

static bool take(png_t *p, uint8_t *out, size_t n) {
    if (n > PNG_LIMIT - p->consumed || p->read(p->source, out, n) != n) return false;
    p->consumed += n;
    return true;
}

static bool tag(const png_t *p, const char *type) {
    return !memcmp(p->type, type, 4);
}

static bool chunk(png_t *p) {
    uint8_t data[8];
    if (!take(p, data, sizeof(data))) return false;
    p->left = big(data, 4);
    memcpy(p->type, data + 4, 4);
    p->crc = png_crc(0, p->type, 4);
    return p->left <= PNG_LIMIT;
}

static bool chunk_data(png_t *p, uint8_t *out, unsigned n) {
    if (n > p->left || !take(p, out, n)) return false;
    p->left -= n;
    p->crc = png_crc(p->crc, out, n);
    return true;
}

static bool end_chunk(png_t *p) {
    uint8_t crc[4];
    return !p->left && take(p, crc, sizeof(crc)) && p->crc == big(crc, 4);
}

static bool drop_chunk(png_t *p) {
    while (p->left) {
        unsigned n = p->left < sizeof(p->input) ? p->left : sizeof(p->input);
        if (!chunk_data(p, p->input, n)) return false;
    }
    return end_chunk(p);
}

static pjpg_status png_header(png_t *p) {
    static const uint8_t signature[] = {137,80,78,71,13,10,26,10};
    uint8_t header[13];
    if (!take(p, header, sizeof(signature)) || memcmp(header, signature, sizeof(signature)) ||
        !chunk(p) || !tag(p, "IHDR") || p->left != sizeof(header) ||
        !chunk_data(p, header, sizeof(header)) || !end_chunk(p)) return PJPG_INVALID;
    p->width = big(header, 4);
    p->height = big(header + 4, 4);
    if (!p->width || p->width > PNG_MAX_WIDTH || !p->height ||
        p->height > PNG_MAX_PIXELS / p->width || p->height > UINT16_MAX) return PJPG_UNSUPPORTED;
    p->depth = header[8];
    p->color = header[9];
    if (header[10] || header[11] || header[12]) return PJPG_UNSUPPORTED;
    if (p->depth != 1 && p->depth != 2 && p->depth != 4 && p->depth != 8 && p->depth != 16)
        return PJPG_INVALID;
    switch (p->color) {
        case PNG_GRAY: p->channels = 1; break;
        case PNG_RGB: p->channels = 3; break;
        case PNG_INDEX:
            if (p->depth == 16) return PJPG_INVALID;
            p->channels = 1;
            break;
        case PNG_GRAY_ALPHA: p->channels = 2; break;
        case PNG_RGBA: p->channels = 4; break;
        default: return PJPG_INVALID;
    }
    if (p->channels > 1 && p->depth < 8) return PJPG_INVALID;
    p->stride = (p->width * p->channels * p->depth + 7) / 8;
    p->bpp = (p->channels * p->depth + 7) / 8;
    while (chunk(p)) {
        if (tag(p, "IDAT")) return p->color != PNG_INDEX || p->palette_size ? PJPG_OK : PJPG_INVALID;
        if (tag(p, "PLTE")) {
            if (!p->left || p->left % 3 || p->left > 768 || p->palette_size) return PJPG_INVALID;
            p->palette_size = p->left / 3;
            if (p->color == PNG_INDEX && p->palette_size > (1u << p->depth)) return PJPG_INVALID;
            for (unsigned i = 0; i < p->palette_size; i++) {
                if (!chunk_data(p, p->palette[i], 3)) return PJPG_INVALID;
                p->palette[i][3] = 255;
            }
        } else if (tag(p, "tRNS")) {
            if (p->has_transparency) return PJPG_INVALID;
            p->has_transparency = true;
            if (p->color == PNG_INDEX) {
                if (!p->palette_size || p->left > p->palette_size) return PJPG_INVALID;
                for (unsigned i = 0; p->left; i++)
                    if (!chunk_data(p, &p->palette[i][3], 1)) return PJPG_INVALID;
            } else if (p->color == PNG_GRAY || p->color == PNG_RGB) {
                if (p->left != 2 * p->channels ||
                    !chunk_data(p, header, 2 * p->channels)) return PJPG_INVALID;
                for (unsigned i = 0; i < p->channels; i++)
                    p->transparent[i] = (uint16_t)big(header + i * 2, 2);
            } else return PJPG_INVALID;
        } else if (!(p->type[0] & 32)) return PJPG_UNSUPPORTED;
        if (!drop_chunk(p)) return PJPG_INVALID;
    }
    return PJPG_INVALID;
}

// The zlib stream may span any number of consecutive IDAT chunks.
static int png_input(png_t *p) {
    while (tag(p, "IDAT")) {
        if (p->left) {
            unsigned n = p->left < sizeof(p->input) ? p->left : sizeof(p->input);
            return chunk_data(p, p->input, n) ? (int)n : -1;
        }
        if (!end_chunk(p) || !chunk(p)) return -1;
    }
    return 0;
}

static bool png_end(png_t *p) {
    if (png_input(p) != 0) return false;
    while (!tag(p, "IEND")) {
        if (!(p->type[0] & 32) || !drop_chunk(p) || !chunk(p)) return false;
    }
    return end_chunk(p);
}

static unsigned paeth(unsigned a, unsigned b, unsigned c) {
    int estimate = (int)a + (int)b - (int)c;
    int da = abs(estimate - (int)a), db = abs(estimate - (int)b), dc = abs(estimate - (int)c);
    return da <= db && da <= dc ? a : db <= dc ? b : c;
}

static unsigned sample(const png_t *p, unsigned at) {
    if (p->depth >= 8) return big(p->line + at * (p->depth / 8), p->depth / 8);
    unsigned bit = at * p->depth;
    return (p->line[bit / 8] >> (8 - p->depth - bit % 8)) & ((1u << p->depth) - 1);
}

static unsigned to_u8(unsigned v, unsigned depth) {
    return depth == 16 ? v >> 8 : depth == 8 ? v : v * 255 / ((1u << depth) - 1);
}

static bool emit_row(png_t *p) {
    static const uint8_t paper[] = {242,234,213};
    for (unsigned x = 0; x < p->out_w; x++) {
        unsigned group = (p->view.x + x * p->view.width / p->out_w) * p->channels;
        unsigned alpha = 255, rgb[3];
        unsigned a = sample(p, group);
        if (p->color == PNG_INDEX) {
            if (a >= p->palette_size) return false;
            for (unsigned c = 0; c < 3; c++) rgb[c] = p->palette[a][c];
            alpha = p->palette[a][3];
        } else if (p->color == PNG_GRAY || p->color == PNG_GRAY_ALPHA) {
            rgb[0] = rgb[1] = rgb[2] = to_u8(a, p->depth);
            if (p->color == PNG_GRAY_ALPHA) alpha = to_u8(sample(p, group + 1), p->depth);
            else if (p->has_transparency && a == p->transparent[0]) alpha = 0;
        } else {
            unsigned b = sample(p, group + 1), c = sample(p, group + 2);
            rgb[0] = to_u8(a, p->depth);
            rgb[1] = to_u8(b, p->depth);
            rgb[2] = to_u8(c, p->depth);
            if (p->color == PNG_RGBA) alpha = to_u8(sample(p, group + 3), p->depth);
            else if (p->has_transparency && a == p->transparent[0] && b == p->transparent[1] &&
                     c == p->transparent[2]) alpha = 0;
        }
        for (unsigned c = 0; c < 3; c++)
            p->rgb[3 * x + c] = (uint8_t)((rgb[c] * alpha + paper[c] * (255 - alpha) + 127) / 255);
    }
    return p->tile(p->output, 0, p->emitted++, p->out_w, 1, p->rgb);
}

typedef enum { PNG_MORE, PNG_OUTPUT_COMPLETE, PNG_OUTPUT_INVALID, PNG_TILE_FAILED } png_output_t;

static png_output_t unfilter(png_t *p, const uint8_t *data, size_t n, bool crop) {
    while (n--) {
        unsigned value = *data++;
        if (p->row == p->height) return PNG_OUTPUT_INVALID;
        if (!p->pos) {
            if (value > 4) return PNG_OUTPUT_INVALID;
            p->filter = value;
            p->pos = 1;
            continue;
        }
        unsigned i = p->pos++ - 1, slot = i % p->bpp;
        unsigned a = 0, b = p->line[i], c = 0;
        if (i >= p->bpp) {
            a = p->line[i - p->bpp];
            c = p->former[slot];
        }
        p->former[slot] = b;
        switch (p->filter) {
            case 1: value += a; break;
            case 2: value += b; break;
            case 3: value += (a + b) / 2; break;
            case 4: value += paeth(a, b, c); break;
        }
        p->line[i] = (uint8_t)value;
        if (i + 1 == p->stride) {
            if (p->emitted < p->out_h &&
                p->row == p->view.y + p->emitted * p->view.height / p->out_h &&
                !emit_row(p)) return PNG_TILE_FAILED;
            p->row++;
            p->pos = 0;
            if (crop && p->emitted == p->out_h) return PNG_OUTPUT_COMPLETE;
        }
    }
    return PNG_MORE;
}

static pjpg_status png_pixels(png_t *p, bool crop) {
#ifdef ESP_PLATFORM
    const unsigned buffer_size = PNG_WINDOW_BYTES;
    tinfl_decompressor *inflate_state = malloc(sizeof(*inflate_state));
    if (!inflate_state) return PJPG_ABORTED;
    tinfl_init(inflate_state);
    unsigned cursor = 0;
#else
    const unsigned buffer_size = 4096;
    z_stream inflate_state = {0};
    if (inflateInit(&inflate_state) != Z_OK) return PJPG_ABORTED;
#endif
    uint8_t *buffer = malloc(buffer_size);
    pjpg_status status = buffer ? PJPG_INVALID : PJPG_ABORTED;
    int avail = 0;
    size_t input_pos = 0;
    bool source_done = false;
    while (buffer) {
        if (!avail && !source_done) {
            avail = png_input(p);
            if (avail < 0) break;
            source_done = avail == 0;
            input_pos = 0;
        }
        size_t consumed, produced;
        const uint8_t *out;
        bool done;
#ifdef ESP_PLATFORM
        consumed = (size_t)avail;
        produced = buffer_size - cursor;
        unsigned flags = TINFL_FLAG_PARSE_ZLIB_HEADER |
                         (source_done ? 0 : TINFL_FLAG_HAS_MORE_INPUT);
        tinfl_status rc = tinfl_decompress(inflate_state, p->input + input_pos, &consumed,
                                             buffer, buffer + cursor, &produced, flags);
        if (rc < TINFL_STATUS_DONE) break;
        done = rc == TINFL_STATUS_DONE;
        out = buffer + cursor;
        cursor = (cursor + produced) & (PNG_WINDOW_BYTES - 1);
#else
        inflate_state.next_in = p->input + input_pos;
        inflate_state.avail_in = avail;
        inflate_state.next_out = buffer;
        inflate_state.avail_out = buffer_size;
        int rc = inflate(&inflate_state, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) break;
        done = rc == Z_STREAM_END;
        consumed = avail - inflate_state.avail_in;
        produced = buffer_size - inflate_state.avail_out;
        out = buffer;
#endif
        avail -= (int)consumed;
        input_pos += consumed;
        png_output_t result = unfilter(p, out, produced, crop);
        if (result == PNG_OUTPUT_COMPLETE) { status = PJPG_OK; break; }
        if (result == PNG_TILE_FAILED) { status = PJPG_ABORTED; break; }
        if (result == PNG_OUTPUT_INVALID) break;
        if (done) {
            if (!avail && p->row == p->height && p->emitted == p->out_h && png_end(p))
                status = PJPG_OK;
            break;
        }
        if (!produced && !consumed && source_done) break;
    }
    free(buffer);
#ifdef ESP_PLATFORM
    free(inflate_state);
#else
    inflateEnd(&inflate_state);
#endif
    return status;
}

pjpg_status epub_png_decode(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                            pjpg_tile_fn tile, void *output, pjpg_info *info,
                            unsigned *decoded) {
    *info = (pjpg_info){0};
    if (decoded) *decoded = 0;
    png_t *p = calloc(1, sizeof(*p));
    if (!p) return PJPG_ABORTED;
    p->read = read;
    p->source = source;
    p->tile = tile;
    p->output = output;
    pjpg_status status = png_header(p);
    if (status == PJPG_OK) {
        p->view = crop ? *crop : (pjpg_crop){0, 0, p->width, p->height};
        if (p->view.x >= p->width || p->view.y >= p->height ||
            !p->view.width || !p->view.height) status = PJPG_INVALID;
    }
    if (status == PJPG_OK) {
        if (p->view.width > p->width - p->view.x) p->view.width = p->width - p->view.x;
        if (p->view.height > p->height - p->view.y) p->view.height = p->height - p->view.y;
        p->out_w = p->view.width;
        p->out_h = p->view.height;
        if (!crop) {
            if (p->out_w > 160) { p->out_h = p->out_h * 160 / p->out_w; p->out_w = 160; }
            if (p->out_h > 120) { p->out_w = p->out_w * 120 / p->out_h; p->out_h = 120; }
            if (!p->out_h) p->out_h = 1;
            if (!p->out_w) p->out_w = 1;
        }
        *info = (pjpg_info){.width = p->width, .height = p->height,
                            .preview_width = p->out_w, .preview_height = p->out_h};
        p->line = calloc(1, p->stride);
        p->rgb = malloc(p->out_w * 3);
        status = p->line && p->rgb ? png_pixels(p, crop != NULL) : PJPG_ABORTED;
        if (decoded) *decoded = p->row;
        info->consumed_bytes = p->consumed;
        free(p->rgb);
        free(p->line);
    }
    free(p);
    return status;
}
