#include "pjpg_preview.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCK = 8, COEFS = 64, COMPONENTS = 3, TABLES = 4,
       MAX_SCANS = 16, MAX_HUFFMAN = 24, BUFFER_BYTES = 512, CHECKPOINTS = 24 };

typedef struct {
    uint32_t offset, end;
    unsigned pos, size;
    uint8_t bytes[BUFFER_BYTES];
} input_t;

typedef struct {
    uint8_t counts[16], symbols[256];
} huffman_t;

typedef struct {
    input_t input;
    unsigned bits, remaining, eob, restart, restart_index;
    unsigned count, ss, se, ah, al;
    uint8_t component[COMPONENTS], table[COMPONENTS];
    int dc[COMPONENTS];
} scan_t;

typedef struct {
    uint32_t offset;
    uint16_t eob;
    int16_t dc[COMPONENTS];
    uint8_t bits, remaining, restart_index;
} scan_cursor_t;

typedef struct pjpg_detail {
    pjpg_read_at_fn read;
    void *source;
    input_t index;
    scan_t scan[MAX_SCANS];
    huffman_t huffman[MAX_HUFFMAN];
    unsigned scans, definitions, width, height, components, restart;
    uint8_t quant[TABLES][COEFS], quant_sel[COMPONENTS], ids[COMPONENTS];
    uint8_t current[2][TABLES], progression[COMPONENTS][COEFS];
    unsigned checkpoint_stride, last_checkpoint;
    scan_cursor_t *checkpoints;
} detail_t;

static int byte(detail_t *d, input_t *in) {
    if (in->pos == in->size) {
        size_t want = in->end - in->offset;
        if (want > sizeof(in->bytes)) want = sizeof(in->bytes);
        if (!want) return -1;
        if (d->read(d->source, in->offset, in->bytes, want) != want) return -1;
        in->offset += want;
        in->pos = 0;
        in->size = want;
    }
    return in->bytes[in->pos++];
}

static unsigned position(const input_t *in) {
    return in->offset - (in->size - in->pos);
}

static int word(detail_t *d) {
    int hi = byte(d, &d->index), lo = byte(d, &d->index);
    return hi < 0 || lo < 0 ? -1 : hi * 256 + lo;
}

static int marker(detail_t *d, input_t *in) {
    int m;
    do { m = byte(d, in); } while (m == 255);
    return m;
}

static bool quant_tables(detail_t *d, unsigned left) {
    while (left) {
        int q = byte(d, &d->index);
        if (q < 0 || q >= TABLES || left < 1 + COEFS || d->quant[q][0]) return false;
        for (unsigned k = 0; k < COEFS; k++) {
            int v = byte(d, &d->index);
            if (v <= 0) return false;
            d->quant[q][k] = (uint8_t)v;
        }
        left -= 1 + COEFS;
    }
    return true;
}

static bool huffman_tables(detail_t *d, unsigned left) {
    while (left) {
        if (left < 17 || d->definitions == MAX_HUFFMAN) return false;
        int spec = byte(d, &d->index);
        if (spec < 0 || (spec >> 4) > 1 || (spec & 15) >= TABLES) return false;
        d->current[spec >> 4][spec & 15] = ++d->definitions;
        huffman_t *h = &d->huffman[d->definitions - 1];
        unsigned total = 0, room = 1;
        for (unsigned j = 0; j < 16; j++) {
            int v = byte(d, &d->index);
            room *= 2;
            if (v < 0 || (unsigned)v >= room) return false;
            h->counts[j] = (uint8_t)v;
            room -= (unsigned)v;
            total += (unsigned)v;
        }
        if (!total || total > sizeof(h->symbols) || total > left - 17) return false;
        for (unsigned j = 0; j < total; j++) {
            int v = byte(d, &d->index);
            if (v < 0) return false;
            h->symbols[j] = (uint8_t)v;
        }
        left -= 17 + total;
    }
    return true;
}

static pjpg_status detail_frame(detail_t *d, unsigned length) {
    if (length < 6 || d->components) return PJPG_INVALID;
    int precision = byte(d, &d->index), height = word(d), width = word(d);
    int count = byte(d, &d->index);
    if (precision != 8 || (count != 1 && count != COMPONENTS)) return PJPG_UNSUPPORTED;
    if (width < 1 || height < 1 || length != 6u + 3u * (unsigned)count) return PJPG_INVALID;
    for (int i = 0; i < count; i++) {
        int id = byte(d, &d->index), sampling = byte(d, &d->index), q = byte(d, &d->index);
        if (id < 0 || q < 0 || q >= TABLES) return PJPG_INVALID;
        // All scans must visit blocks in the same spatial order.
        if ((count != 1 && (id != i + 1 || sampling != 0x11)) ||
            (count == 1 && sampling != 0x11)) return PJPG_UNSUPPORTED;
        d->ids[i] = (uint8_t)id;
        d->quant_sel[i] = (uint8_t)q;
    }
    d->width = (unsigned)width;
    d->height = (unsigned)height;
    d->components = (unsigned)count;
    return PJPG_OK;
}

static bool scan_header(detail_t *d, unsigned length, scan_t *s) {
    int count = byte(d, &d->index);
    if (count < 1 || (unsigned)count > d->components ||
        length != 4u + 2u * (unsigned)count) return false;
    unsigned used = 0;
    uint8_t selectors[COMPONENTS];
    for (int j = 0; j < count; j++) {
        int id = byte(d, &d->index), spec = byte(d, &d->index);
        unsigned c = 0;
        while (c < d->components && d->ids[c] != id) c++;
        if (c == d->components || (used & (1u << c)) ||
            spec < 0 || (spec >> 4) >= TABLES || (spec & 15) >= TABLES ||
            !d->quant[d->quant_sel[c]][0]) return false;
        used |= 1u << c;
        s->component[j] = (uint8_t)c;
        selectors[j] = (uint8_t)spec;
    }
    int ss = byte(d, &d->index), se = byte(d, &d->index), a = byte(d, &d->index);
    if (ss < 0 || se < ss || se >= COEFS || a < 0 ||
        (ss == 0 ? se != 0 : count != 1)) return false;
    int ah = a >> 4, al = a & 15;
    if (al > 13 || (ah && ah != al + 1)) return false;
    for (int j = 0; j < count; j++) {
        uint8_t *p = d->progression[s->component[j]];
        if (ss && p[0] == 255) return false;
        for (int k = ss; k <= se; k++) {
            if (p[k] != (ah ? ah : 255)) return false;
            p[k] = (uint8_t)al;
        }
        if (ss || !ah) {
            s->table[j] = d->current[ss != 0][ss ? selectors[j] & 15 : selectors[j] >> 4];
            if (!s->table[j]) return false;
        }
    }
    s->count = (unsigned)count;
    s->ss = (unsigned)ss;
    s->se = (unsigned)se;
    s->ah = (unsigned)ah;
    s->al = (unsigned)al;
    s->restart = d->restart;
    s->input.offset = position(&d->index);
    return true;
}

static pjpg_status index_scans(detail_t *d) {
    if (word(d) != 0xffd8 || byte(d, &d->index) != 255) return PJPG_INVALID;
    int m = marker(d, &d->index);
    while (m > 0 && m != 217) {
        int size = word(d);
        if (size < 2 || (unsigned)(size - 2) > d->index.end - position(&d->index)) return PJPG_INVALID;
        unsigned len = (unsigned)size - 2;
        switch (m) {
            case 0xc2: {
                pjpg_status status = detail_frame(d, len);
                if (status != PJPG_OK) return status;
                break;
            }
            case 0xdb:
                if (!quant_tables(d, len)) return PJPG_UNSUPPORTED;
                break;
            case 0xc4:
                if (!huffman_tables(d, len)) return PJPG_INVALID;
                break;
            case 0xdd: {
                if (len != 2) return PJPG_INVALID;
                int interval = word(d);
                if (interval < 0) return PJPG_INVALID;
                d->restart = (unsigned)interval;
                break;
            }
            case 0xda: {
                if (d->scans == MAX_SCANS) return PJPG_UNSUPPORTED;
                scan_t *s = &d->scan[d->scans++];
                if (!scan_header(d, len, s)) return PJPG_INVALID;
                int next;
                do {
                    do {
                        s->input.end = position(&d->index);
                        next = byte(d, &d->index);
                    } while (next >= 0 && next != 255);
                    if (next < 0) return PJPG_INVALID;
                    m = marker(d, &d->index);
                } while (!m || (m >= 208 && m <= 215));
                continue;
            }
            default:
                if ((m >= 0xc0 && m <= 0xcf) || m == 0xcc) return PJPG_UNSUPPORTED;
                for (unsigned j = 0; j < len; j++)
                    if (byte(d, &d->index) < 0) return PJPG_INVALID;
                break;
        }
        if (byte(d, &d->index) != 255) return PJPG_INVALID;
        m = marker(d, &d->index);
    }
    if (m != 217 || !d->scans) return PJPG_INVALID;
    for (unsigned c = 0; c < d->components; c++)
        if (d->progression[c][0] == 255) return PJPG_INVALID;
    return PJPG_OK;
}

static int bits(detail_t *d, scan_t *s, unsigned n) {
    unsigned v = 0;
    for (; n; n--) {
        if (!s->remaining) {
            int b = byte(d, &s->input);
            if (b < 0 || (b == 255 && byte(d, &s->input) != 0)) return -1;
            s->bits = (unsigned)b;
            s->remaining = 8;
        }
        v = (v << 1) | ((s->bits >> --s->remaining) & 1u);
    }
    return (int)v;
}

static int symbol(detail_t *d, scan_t *s, unsigned table) {
    const huffman_t *h = &d->huffman[table - 1];
    unsigned code = 0, first = 0, offset = 0;
    for (unsigned len = 0; len < 16; len++) {
        int b = bits(d, s, 1);
        if (b < 0) return -1;
        code = code * 2 + (unsigned)b;
        unsigned count = h->counts[len];
        if (code >= first && code - first < count) return h->symbols[offset + code - first];
        offset += count;
        first = (first + count) * 2;
    }
    return -1;
}

static int extend(int raw, int n) {
    return n && raw < (1 << (n - 1)) ? raw - ((1 << n) - 1) : raw;
}

static bool refine(detail_t *d, scan_t *s, int16_t *coef, int delta) {
    int correction = bits(d, s, 1);
    if (correction < 0) return false;
    if (correction) *coef += *coef < 0 ? -delta : delta;
    return *coef >= -2048 && *coef <= 2047;
}

static bool ac_block(detail_t *d, scan_t *s, int16_t *block) {
    unsigned k = s->ss;
    int delta = 1 << s->al;
    while (k <= s->se && !s->eob) {
        int sym = symbol(d, s, s->table[0]);
        if (sym < 0) return false;
        int run = sym >> 4, n = sym & 15, value = 0;
        if (n) {
            if (n > 10 || (s->ah && n != 1)) return false;
            int raw = bits(d, s, (unsigned)n);
            if (raw < 0) return false;
            value = extend(raw, n) * delta;
            if (value < -2048 || value > 2047) return false;
        } else if (run < 15) {
            int extra = bits(d, s, (unsigned)run);
            if (extra < 0) return false;
            s->eob = (1u << run) + (unsigned)extra;
            break;
        }
        // A zero run skips zero coefficients only. Refinement still consumes
        // a bit for every already nonzero coefficient encountered.
        while (k <= s->se && (block[k] || run)) {
            if (block[k]) {
                if (!s->ah || !refine(d, s, &block[k], delta)) return false;
            } else run--;
            k++;
        }
        if (k > s->se) return false;
        block[k++] = (int16_t)value;
    }
    if (s->eob) {
        if (s->ah) {
            for (; k <= s->se; k++)
                if (block[k] && !refine(d, s, &block[k], delta)) return false;
        }
        s->eob--;
    }
    return true;
}

static bool decode_block(detail_t *d, scan_t *s, unsigned index,
                         int16_t block[COMPONENTS][COEFS]) {
    if (s->restart && index && index % s->restart == 0) {
        if (s->eob || byte(d, &s->input) != 255 ||
            marker(d, &s->input) != (int)(208 + s->restart_index % 8)) return false;
        s->remaining = 0;
        s->restart_index++;
        memset(s->dc, 0, sizeof(s->dc));
    }
    if (s->ss) return ac_block(d, s, block[s->component[0]]);
    for (unsigned j = 0; j < s->count; j++) {
        int16_t *dc = &block[s->component[j]][0];
        if (s->ah) {
            int b = bits(d, s, 1);
            if (b < 0) return false;
            *dc = (int16_t)(*dc | (b << s->al));
        } else {
            int n = symbol(d, s, s->table[j]);
            if (n < 0 || n > 11) return false;
            int raw = bits(d, s, (unsigned)n);
            if (raw < 0) return false;
            int pred = s->dc[j] + extend(raw, n);
            if (pred < (-2048 >> s->al) || pred > (2047 >> s->al)) return false;
            s->dc[j] = pred;
            *dc = (int16_t)(pred * (1 << s->al));
        }
    }
    return true;
}

static const uint8_t natural[COEFS] = {
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63
};

// Q8 samples of cos((2*x+1)*u*pi/16)*C(u)/2, where C(0)=1/sqrt(2).
static const int8_t basis[BLOCK][BLOCK] = {
    {91,91,91,91,91,91,91,91}, {126,106,71,25,-25,-71,-106,-126},
    {118,49,-49,-118,-118,-49,49,118}, {106,-25,-126,-71,71,126,25,-106},
    {91,-91,-91,91,91,-91,-91,91}, {71,-126,25,106,-106,-25,126,-71},
    {49,-118,118,-49,-49,118,-118,49}, {25,-71,106,-126,126,-106,71,-25}
};

static uint8_t clip(int32_t v) {
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

static void idct(const int16_t *coef, const uint8_t *quant, uint8_t *pixels) {
    int32_t src[COEFS], horizontal[COEFS];
    for (unsigned i = 0; i < COEFS; i++) src[natural[i]] = (int32_t)coef[i] * quant[i];
    for (unsigned v = 0; v < BLOCK; v++) {
        for (unsigned x = 0; x < BLOCK; x++) {
            int32_t sum = 0;
            for (unsigned u = 0; u < BLOCK; u++) sum += src[v * BLOCK + u] * basis[u][x];
            horizontal[v * BLOCK + x] = (sum + 128) >> 8;
        }
    }
    for (unsigned y = 0; y < BLOCK; y++) {
        for (unsigned x = 0; x < BLOCK; x++) {
            int32_t sum = 0;
            for (unsigned v = 0; v < BLOCK; v++) sum += horizontal[v * BLOCK + x] * basis[v][y];
            pixels[y * BLOCK + x] = clip(128 + ((sum + 128) >> 8));
        }
    }
}

static void save_checkpoint(detail_t *d, unsigned row) {
    if (!d->checkpoints || row % d->checkpoint_stride) return;
    const unsigned n = row / d->checkpoint_stride;
    if (n <= d->last_checkpoint) return;
    scan_cursor_t *c = d->checkpoints + n * d->scans;
    for (unsigned i = 0; i < d->scans; i++) {
        const scan_t *s = &d->scan[i];
        c[i] = (scan_cursor_t){.offset = position(&s->input), .eob = s->eob,
                               .bits = s->bits, .remaining = s->remaining,
                               .restart_index = s->restart_index & 7};
        for (unsigned j = 0; j < COMPONENTS; j++) c[i].dc[j] = (int16_t)s->dc[j];
    }
    d->last_checkpoint = n;
}

static unsigned seek_row(detail_t *d, unsigned row) {
    unsigned n = row / d->checkpoint_stride;
    if (n > d->last_checkpoint) n = d->last_checkpoint;
    const scan_cursor_t *c = d->checkpoints + n * d->scans;
    for (unsigned i = 0; i < d->scans; i++) {
        scan_t *s = &d->scan[i];
        s->input.offset = c[i].offset;
        s->input.pos = s->input.size = 0;
        s->eob = c[i].eob;
        s->bits = c[i].bits;
        s->remaining = c[i].remaining;
        s->restart_index = c[i].restart_index;
        for (unsigned j = 0; j < COMPONENTS; j++) s->dc[j] = c[i].dc[j];
    }
    return n * d->checkpoint_stride;
}

static pjpg_status render_crop(detail_t *d, pjpg_crop crop, pjpg_tile_fn tile, void *output,
                               unsigned *decoded) {
    unsigned right = crop.x + crop.width, bottom = crop.y + crop.height;
    const unsigned first = seek_row(d, crop.y / BLOCK);
    unsigned index = first * ((d->width + BLOCK - 1) / BLOCK);
    for (unsigned y = first * BLOCK; y < bottom; y += BLOCK) {
        save_checkpoint(d, y / BLOCK);
        for (unsigned x = 0; x < d->width; x += BLOCK) {
            if (y + BLOCK >= bottom && x >= right) return PJPG_OK;
            int16_t coef[COMPONENTS][COEFS] = {0};
            for (unsigned i = 0; i < d->scans; i++)
                if (!decode_block(d, &d->scan[i], index, coef)) return PJPG_INVALID;
            index++;
            (*decoded)++;
            if (y + BLOCK <= crop.y || x + BLOCK <= crop.x || x >= right) continue;
            uint8_t channels[COMPONENTS][COEFS], rgb[COEFS * 3];
            for (unsigned c = 0; c < d->components; c++)
                idct(coef[c], d->quant[d->quant_sel[c]], channels[c]);
            unsigned left = x < crop.x ? crop.x : x;
            unsigned top = y < crop.y ? crop.y : y;
            unsigned w = x + BLOCK > right ? right - left : x + BLOCK - left;
            unsigned h = y + BLOCK > bottom ? bottom - top : y + BLOCK - top;
            uint8_t *p = rgb;
            for (unsigned dy = 0; dy < h; dy++) {
                for (unsigned dx = 0; dx < w; dx++, p += 3) {
                    unsigned k = (top - y + dy) * BLOCK + left - x + dx;
                    int lum = channels[0][k];
                    if (d->components == 1) p[0] = p[1] = p[2] = (uint8_t)lum;
                    else {
                        int cb = channels[1][k] - 128, cr = channels[2][k] - 128;
                        p[0] = clip(lum + ((91881 * cr + 32768) >> 16));
                        p[1] = clip(lum + ((-22554 * cb - 46802 * cr + 32768) >> 16));
                        p[2] = clip(lum + ((116130 * cb + 32768) >> 16));
                    }
                }
            }
            if (!tile(output, left - crop.x, top - crop.y, w, h, rgb)) return PJPG_ABORTED;
        }
    }
    return PJPG_OK;
}

pjpg_status pjpg_detail_open(pjpg_detail **out, pjpg_read_at_fn read, void *source,
                             uint32_t length) {
    *out = NULL;
    detail_t *d = calloc(1, sizeof(*d));
    if (!d) return PJPG_ABORTED;
    d->read = read;
    d->source = source;
    d->index.end = length;
    memset(d->progression, 255, sizeof(d->progression));
    pjpg_status status = index_scans(d);
    if (status == PJPG_OK) {
        unsigned rows = (d->height + BLOCK - 1) / BLOCK;
        d->checkpoint_stride = (rows + CHECKPOINTS - 1) / CHECKPOINTS;
        const unsigned count = (rows + d->checkpoint_stride - 1) / d->checkpoint_stride;
        d->checkpoints = calloc(count * d->scans, sizeof(*d->checkpoints));
        if (!d->checkpoints) status = PJPG_ABORTED;
        else for (unsigned i = 0; i < d->scans; i++)
            d->checkpoints[i].offset = d->scan[i].input.offset;
    }
    if (status == PJPG_OK) *out = d;
    else free(d);
    return status;
}

void pjpg_detail_close(pjpg_detail *image) {
    if (!image) return;
    free(image->checkpoints);
    free(image);
}

pjpg_status pjpg_detail_crop(pjpg_detail *image, pjpg_crop crop, pjpg_tile_fn tile,
                             void *output, pjpg_info *info, unsigned *decoded) {
    *info = (pjpg_info){.width = image->width, .height = image->height,
                        .decoder_buffers = sizeof(*image)};
    *decoded = 0;
    if (!crop.width || !crop.height || crop.x >= image->width || crop.y >= image->height)
        return PJPG_INVALID;
    if (crop.width > image->width - crop.x) crop.width = image->width - crop.x;
    if (crop.height > image->height - crop.y) crop.height = image->height - crop.y;
    info->preview_width = crop.width;
    info->preview_height = crop.height;
    return render_crop(image, crop, tile, output, decoded);
}

pjpg_status pjpg_native_crop(pjpg_read_at_fn read, void *source, uint32_t length,
                             pjpg_crop crop, pjpg_tile_fn tile, void *output,
                             pjpg_info *info) {
    *info = (pjpg_info){0};
    detail_t *image;
    pjpg_status status = pjpg_detail_open(&image, read, source, length);
    if (status != PJPG_OK) return status;
    unsigned decoded;
    status = pjpg_detail_crop(image, crop, tile, output, info, &decoded);
    pjpg_detail_close(image);
    return status;
}
