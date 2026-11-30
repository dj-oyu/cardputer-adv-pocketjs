#include "pjpg_preview.h"

#include <stdbool.h>
#include <string.h>

enum { INPUT_BYTES = 512, MAX_COMPONENTS = 3, TABLES = 4, MAX_SIDE = 4 };

typedef struct {
    uint8_t counts[16], symbols[16], size;
} huffman;

typedef struct {
    uint8_t id, h, v, quant;
    int32_t prediction;
} component;

typedef struct {
    pjpg_read_fn read;
    void *context;
    uint8_t input[INPUT_BYTES];
    size_t pos, end, consumed;
    huffman dc[TABLES];
    uint16_t quant[TABLES];
    component comp[MAX_COMPONENTS];
    unsigned width, height, count, h, v;
    unsigned bits_left, bits;
} decoder;

static int next(decoder *d) {
    if (d->pos == d->end) {
        d->end = d->read(d->context, d->input, sizeof(d->input));
        d->pos = 0;
        if (!d->end || d->end > sizeof(d->input)) return -1;
    }
    d->consumed++;
    return d->input[d->pos++];
}

static int u16(decoder *d) {
    int hi = next(d), lo = next(d);
    return hi < 0 || lo < 0 ? -1 : (hi << 8) | lo;
}

static bool skip(decoder *d, unsigned n) {
    for (; n; n--) if (next(d) < 0) return false;
    return true;
}

static bool define_quant(decoder *d, unsigned left) {
    while (left) {
        int format = next(d);
        if (format < 0 || (format & 15) >= TABLES || (format >> 4) > 1) return false;
        unsigned bytes = (format & 16) ? 2 : 1;
        if (left < 1 + 64 * bytes) return false;
        int dc = bytes == 1 ? next(d) : u16(d);
        if (dc <= 0 || !skip(d, 63 * bytes)) return false;
        d->quant[format & 15] = (uint16_t)dc;
        left -= 1 + 64 * bytes;
    }
    return true;
}

static bool define_huffman(decoder *d, unsigned left) {
    while (left) {
        if (left < 17) return false;
        int format = next(d);
        if (format < 0 || (format & 15) >= TABLES || (format >> 4) > 1) return false;
        huffman *h = &d->dc[format & 15];
        unsigned count = 0, limit = 1;
        for (unsigned i = 0; i < 16; i++) {
            int n = next(d);
            limit <<= 1;
            if (n < 0 || (unsigned)n > limit) return false;
            limit -= (unsigned)n;
            count += (unsigned)n;
            if (!(format & 16)) h->counts[i] = (uint8_t)n;
        }
        if (!count || left - 17 < count) return false;
        if (format & 16) {
            if (count > 256 || !skip(d, count)) return false;
        } else {
            if (count > sizeof(h->symbols)) return false;
            h->size = (uint8_t)count;
            for (unsigned i = 0; i < count; i++) {
                int symbol = next(d);
                if (symbol < 0 || symbol > 11) return false;
                h->symbols[i] = (uint8_t)symbol;
            }
        }
        left -= 17 + count;
    }
    return true;
}

static pjpg_status frame(decoder *d, unsigned length) {
    if (d->count || length < 6) return PJPG_INVALID;
    int precision = next(d), height = u16(d), width = u16(d), count = next(d);
    if (precision != 8 || (count != 1 && count != MAX_COMPONENTS)) return PJPG_UNSUPPORTED;
    if (height <= 0 || width <= 0 || length != (unsigned)(6 + 3 * count)) return PJPG_INVALID;
    d->count = count;
    d->width = width;
    d->height = height;
    unsigned blocks = 0;
    for (int i = 0; i < count; i++) {
        int id = next(d), sampling = next(d), quant = next(d);
        if (id < 0 || sampling < 0 || quant < 0 || quant >= TABLES) return PJPG_INVALID;
        if (count == 3 && id != i + 1) return PJPG_UNSUPPORTED; /* YCbCr */
        unsigned x = (unsigned)sampling >> 4, y = (unsigned)sampling & 15;
        if (!x || !y || x > MAX_SIDE || y > MAX_SIDE) return PJPG_INVALID;
        if (count == 1) x = y = 1;
        d->comp[i] = (component){.id = id, .h = x, .v = y, .quant = quant};
        blocks += x * y;
        if (x > d->h) d->h = x;
        if (y > d->v) d->v = y;
    }
    if (blocks > 10) return PJPG_UNSUPPORTED;
    for (unsigned i = 0; i < d->count; i++)
        if (d->h % d->comp[i].h || d->v % d->comp[i].v) return PJPG_UNSUPPORTED;
    return PJPG_OK;
}

static int bit(decoder *d) {
    if (!d->bits_left) {
        int value = next(d);
        if (value < 0 || (value == 255 && next(d) != 0)) return -1;
        d->bits = (unsigned)value;
        d->bits_left = 8;
    }
    return (d->bits >> --d->bits_left) & 1;
}

static bool difference(decoder *d, const huffman *h, int *diff) {
    unsigned code = 0, first = 0, start = 0;
    for (unsigned i = 0; i < 16; i++) {
        int b = bit(d);
        if (b < 0) return false;
        code = (code << 1) | (unsigned)b;
        unsigned count = h->counts[i];
        if (code >= first && code - first < count) {
            unsigned bits = h->symbols[start + code - first];
            unsigned v = 0;
            for (unsigned j = 0; j < bits; j++) {
                b = bit(d);
                if (b < 0) return false;
                v = (v << 1) | (unsigned)b;
            }
            *diff = (int)v;
            if (bits && v < (1u << (bits - 1))) *diff -= (1 << bits) - 1;
            return true;
        }
        start += count;
        first = (first + count) << 1;
    }
    return false;
}

static int32_t rounded(int32_t n, int32_t unit) {
    n += unit / 2;
    return n < 0 ? (n - unit + 1) / unit : n / unit;
}

static uint8_t byte_clamp(int32_t n) {
    return n < 0 ? 0 : n > 255 ? 255 : (uint8_t)n;
}

static void ycbcr(uint8_t *dst, int y, int cb, int cr) {
    cb -= 128;
    cr -= 128;
    dst[0] = byte_clamp(y + rounded(91881 * cr, 65536));
    dst[1] = byte_clamp(y + rounded(-22554 * cb - 46802 * cr, 65536));
    dst[2] = byte_clamp(y + rounded(116130 * cb, 65536));
}

static pjpg_status scan(decoder *d, unsigned length, pjpg_tile_fn write, void *context,
                        pjpg_info *info) {
    int count = next(d);
    if (!d->count || count != (int)d->count) return PJPG_UNSUPPORTED;
    if (length != (unsigned)(4 + 2 * count)) return PJPG_INVALID;
    unsigned order[MAX_COMPONENTS], tables[MAX_COMPONENTS], used = 0;
    for (int i = 0; i < count; i++) {
        int id = next(d), selectors = next(d);
        if (selectors < 0 || (selectors >> 4) >= TABLES) return PJPG_INVALID;
        unsigned c = 0;
        while (c < d->count && d->comp[c].id != id) c++;
        if (c == d->count || (used & (1u << c))) return PJPG_INVALID;
        order[i] = c;
        tables[i] = (unsigned)selectors >> 4;
        used |= 1u << c;
        if (!d->quant[d->comp[c].quant] || !d->dc[tables[i]].size) return PJPG_INVALID;
    }
    int ss = next(d), se = next(d), al = next(d);
    if (ss || se || al < 0 || al > 13) return PJPG_UNSUPPORTED;

    unsigned width = (d->width + 7) / 8, height = (d->height + 7) / 8;
    uint8_t samples[MAX_COMPONENTS][MAX_SIDE * MAX_SIDE];
    uint8_t output[MAX_SIDE * MAX_SIDE * 3];
    info->width = d->width;
    info->height = d->height;
    info->preview_width = width;
    info->preview_height = height;
    info->decoder_buffers = sizeof(*d) + sizeof(samples) + sizeof(output) + sizeof(order) + sizeof(tables);
    for (unsigned y = 0; y < height; y += d->v) {
        for (unsigned x = 0; x < width; x += d->h) {
            for (int j = 0; j < count; j++) {
                unsigned i = order[j];
                component *c = &d->comp[i];
                for (unsigned b = 0; b < c->h * c->v; b++) {
                    int diff;
                    if (!difference(d, &d->dc[tables[j]], &diff)) return PJPG_INVALID;
                    c->prediction += diff;
                    if (c->prediction < -2048 || c->prediction > 2047) return PJPG_INVALID;
                    int32_t dc = c->prediction * (1 << al);
                    if (dc < -2048 || dc > 2047) return PJPG_INVALID;
                    samples[i][b] = byte_clamp(128 + rounded(dc * d->quant[c->quant], 8));
                }
            }
            unsigned w = width - x < d->h ? width - x : d->h;
            unsigned h = height - y < d->v ? height - y : d->v;
            uint8_t *dst = output;
            for (unsigned row = 0; row < h; row++) {
                for (unsigned col = 0; col < w; col++) {
                    if (count == 1) dst[0] = dst[1] = dst[2] = samples[0][0];
                    else {
                        uint8_t pixel[MAX_COMPONENTS];
                        for (unsigned i = 0; i < MAX_COMPONENTS; i++) {
                            component *c = &d->comp[i];
                            pixel[i] = samples[i][(row * c->v / d->v) * c->h +
                                                  col * c->h / d->h];
                        }
                        ycbcr(dst, pixel[0], pixel[1], pixel[2]);
                    }
                    dst += 3;
                }
            }
            if (!write(context, x, y, w, h, output)) return PJPG_ABORTED;
        }
    }
    if (next(d) != 255) return PJPG_INVALID;
    int marker;
    do { marker = next(d); } while (marker == 255);
    if (marker <= 0 || (marker >= 208 && marker <= 215)) return PJPG_INVALID;
    info->consumed_bytes = d->consumed;
    return PJPG_OK;
}

pjpg_status pjpg_dc_preview(pjpg_read_fn read, void *source, pjpg_tile_fn tile,
                            void *output, pjpg_info *info) {
    decoder d = {.read = read, .context = source};
    *info = (pjpg_info){0};
    if (u16(&d) != 0xffd8) return PJPG_INVALID;
    for (;;) {
        if (next(&d) != 255) return PJPG_INVALID;
        int marker;
        do { marker = next(&d); } while (marker == 255);
        if (marker <= 0 || marker == 217) return PJPG_INVALID;
        int size = u16(&d);
        if (size < 2) return PJPG_INVALID;
        unsigned length = (unsigned)size - 2;
        switch (marker) {
            case 0xc2: {
                pjpg_status status = frame(&d, length);
                if (status != PJPG_OK) return status;
                break;
            }
            case 0xdb:
                if (!define_quant(&d, length)) return PJPG_INVALID;
                break;
            case 0xc4:
                if (!define_huffman(&d, length)) return PJPG_INVALID;
                break;
            case 0xdd:
                if (length != 2 || u16(&d) != 0) return PJPG_UNSUPPORTED;
                break;
            case 0xda:
                return scan(&d, length, tile, output, info);
            default:
                if (marker >= 0xc0 && marker <= 0xcf) return PJPG_UNSUPPORTED;
                if (!skip(&d, length)) return PJPG_INVALID;
                break;
        }
    }
}
