#include "epub_raster.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
#include "esp_cpu.h"
#include "pjpg_probe.h"
#endif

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
    uint8_t h[COMPONENTS], v[COMPONENTS], max_h, max_v;
    uint8_t current[2][TABLES], progression[COMPONENTS][COEFS];
    unsigned checkpoint_stride, last_checkpoint;
    scan_cursor_t *checkpoints;
} detail_t;

static int byte(detail_t *d, input_t *in) {
    if (in->pos == in->size) {
        size_t want = in->end - in->offset;
        if (want > sizeof(in->bytes)) want = sizeof(in->bytes);
        if (!want) return -1;
        size_t got = d->read(d->source, in->offset, in->bytes, want);
        if (!got || got > want) return -1;
        in->offset += got;
        in->pos = 0;
        in->size = got;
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
        if (sampling < 0) return PJPG_INVALID;
        if ((count == COMPONENTS && id != i + 1) ||
            ((i || count == 1) && sampling != 0x11) ||
            (sampling != 0x11 && sampling != 0x21 && sampling != 0x22 &&
             sampling != 0x12)) return PJPG_UNSUPPORTED;
        d->h[i] = (uint8_t)(sampling >> 4);
        d->v[i] = (uint8_t)(sampling & 15);
        d->ids[i] = (uint8_t)id;
        d->quant_sel[i] = (uint8_t)q;
    }
    d->width = (unsigned)width;
    d->height = (unsigned)height;
    d->components = (unsigned)count;
    d->max_h = d->h[0];
    d->max_v = d->v[0];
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
    if (!coef) return true;
    if (correction) *coef += *coef < 0 ? -delta : delta;
    return *coef >= -2048 && *coef <= 2047;
}

static bool nonzero(const int16_t *block, uint64_t seen, unsigned k) {
    return block ? block[k] != 0 : (seen & (UINT64_C(1) << k)) != 0;
}

static bool ac_block(detail_t *d, scan_t *s, int16_t *block, uint64_t *presence) {
    uint64_t seen = block ? 0 : *presence;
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
        while (k <= s->se && (nonzero(block, seen, k) || run)) {
            if (nonzero(block, seen, k)) {
                if (!s->ah || !refine(d, s, block ? &block[k] : NULL, delta)) return false;
            } else run--;
            k++;
        }
        if (k > s->se) return false;
        if (block) block[k] = (int16_t)value;
        else if (value) seen |= UINT64_C(1) << k;
        k++;
    }
    if (s->eob) {
        if (s->ah) {
            for (; k <= s->se; k++)
                if (nonzero(block, seen, k) &&
                    !refine(d, s, block ? &block[k] : NULL, delta)) return false;
        }
        s->eob--;
    }
    if (!block) *presence = seen;
    return true;
}

static bool restart_block(detail_t *d, scan_t *s, unsigned index) {
    if (s->restart && index && index % s->restart == 0) {
        if (s->eob || byte(d, &s->input) != 255 ||
            marker(d, &s->input) != (int)(208 + s->restart_index % 8)) return false;
        s->remaining = 0;
        s->restart_index++;
        memset(s->dc, 0, sizeof(s->dc));
    }
    return true;
}

static bool dc_block(detail_t *d, scan_t *s, unsigned j, int16_t *dc) {
    if (s->ah) {
        int b = bits(d, s, 1);
        if (b < 0) return false;
        if (dc) *dc = (int16_t)(*dc | (b << s->al));
    } else {
        int n = symbol(d, s, s->table[j]);
        if (n < 0 || n > 11) return false;
        int raw = bits(d, s, (unsigned)n);
        if (raw < 0) return false;
        int pred = s->dc[j] + extend(raw, n);
        if (pred < (-2048 >> s->al) || pred > (2047 >> s->al)) return false;
        s->dc[j] = pred;
        if (dc) *dc = (int16_t)(pred * (1 << s->al));
    }
    return true;
}

static bool decode_block(detail_t *d, scan_t *s, unsigned index,
                         int16_t block[COMPONENTS][COEFS]) {
    if (!restart_block(d, s, index)) return false;
    if (s->ss) return ac_block(d, s, block[s->component[0]], NULL);
    for (unsigned j = 0; j < s->count; j++)
        if (!dc_block(d, s, j, block[s->component[j]])) return false;
    return true;
}

static const uint8_t natural[COEFS] = {
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63
};

// Q8 samples of cos((2*x+1)*u*pi/16)*C(u)/2, where C(0)=1/sqrt(2).
_Alignas(16) static const int16_t basis[BLOCK][BLOCK] = {
    {91,91,91,91,91,91,91,91}, {126,106,71,25,-25,-71,-106,-126},
    {118,49,-49,-118,-118,-49,49,118}, {106,-25,-126,-71,71,126,25,-106},
    {91,-91,-91,91,91,-91,-91,91}, {71,-126,25,106,-106,-25,126,-71},
    {49,-118,118,-49,-49,118,-118,49}, {25,-71,106,-126,126,-106,71,-25}
};

static uint8_t clip(int32_t v) {
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

static void color_pixel(uint8_t *p, int lum, int blue, int red) {
    int cb = blue - 128, cr = red - 128;
    p[0] = clip(lum + ((91881 * cr + 32768) >> 16));
    p[1] = clip(lum + ((-22554 * cb - 46802 * cr + 32768) >> 16));
    p[2] = clip(lum + ((116130 * cb + 32768) >> 16));
}

static void idct_scalar(const int16_t *coef, const uint8_t *quant, uint8_t *pixels) {
    int32_t src[COEFS], horizontal[COEFS];
    for (unsigned i = 0; i < COEFS; i++) src[natural[i]] = (int32_t)coef[i] * quant[i];
    for (unsigned v = 0; v < BLOCK; v++) {
        const int32_t *row = src + v * BLOCK;
        unsigned u = 1;
        while (u < BLOCK && !row[u]) u++;
        if (u == BLOCK) {
            const int32_t dc = (row[0] * basis[0][0] + 128) >> 8;
            for (unsigned x = 0; x < BLOCK; x++) horizontal[v * BLOCK + x] = dc;
            continue;
        }
        for (unsigned x = 0; x < BLOCK; x++) {
            int32_t sum = 0;
            for (unsigned k = 0; k < BLOCK; k++) sum += row[k] * basis[k][x];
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

#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE
// Columns of basis above. Keeping each column contiguous lets the same
// eight-output kernel consume it through 16-bit post-increment broadcasts.
static const int16_t basis_columns[BLOCK][BLOCK] = {
    {91,126,118,106,91,71,49,25}, {91,106,49,-25,-91,-126,-118,-71},
    {91,71,-49,-126,-91,25,118,106}, {91,25,-118,-71,91,106,-49,-126},
    {91,-25,-118,71,91,-106,-49,126}, {91,-71,-49,126,-91,-25,118,-106},
    {91,-106,49,25,-91,126,-118,71}, {91,-126,118,-106,91,-71,49,-25}
};

// vectors holds eight 16-byte-aligned groups of eight source lanes.
// weights is eight signed scalars. QACC is seeded with the rounding bias.
static __attribute__((noinline))
void idct_pie_dot(const int16_t *vectors, const int16_t *weights, int16_t *out) {
    static const int16_t rounding = 128;
    __asm__ volatile(
        "ee.vldbc.16 q2, %[rounding]\n"
        "ee.mov.s16.qacc q2\n"
        "loopgtz %[taps], 1f\n"
        "ee.vld.128.ip q0, %[vectors], 16\n"
        "ee.vldbc.16.ip q1, %[weights], 2\n"
        "ee.vmulas.s16.qacc q0, q1\n"
        "1:\n"
        "ee.srcmb.s16.qacc q0, %[shift], 0\n"
        "ee.vst.128.ip q0, %[out], 0\n"
        : [vectors] "+&a"(vectors), [weights] "+&a"(weights), [out] "+&a"(out)
        : [rounding] "a"(&rounding), [taps] "a"(BLOCK), [shift] "a"(8)
        : "memory");
}

static bool idct_pie(const int16_t *coef, const uint8_t *quant, uint8_t *pixels) {
    int16_t src[COEFS];
    for (unsigned i = 0; i < COEFS; i++) {
        int32_t value = (int32_t)coef[i] * quant[i];
        // With abs(value) <= 8192 the horizontal result stays under
        // 8 * 126 * 8192 / 256 = 32256 in magnitude, so there is no saturation
        // before the second pass. Outside this bound keep the 32-bit path.
        if (value < -8192 || value > 8192) return false;
        src[natural[i]] = (int16_t)value;
    }

    _Alignas(16) int16_t horizontal[COEFS], row[BLOCK];
    for (unsigned v = 0; v < BLOCK; v++) {
        const int16_t *coefficients = src + v * BLOCK;
        int16_t *out = horizontal + v * BLOCK;
        unsigned u = 1;
        while (u < BLOCK && !coefficients[u]) u++;
        if (u == BLOCK) {
            const int16_t dc = (coefficients[0] * basis[0][0] + 128) >> 8;
            for (unsigned x = 0; x < BLOCK; x++) out[x] = dc;
        } else {
            idct_pie_dot(basis[0], coefficients, out);
        }
    }
    for (unsigned y = 0; y < BLOCK; y++) {
        idct_pie_dot(horizontal, basis_columns[y], row);
        // Values outside the signed-16 range already clip to black or white.
        for (unsigned x = 0; x < BLOCK; x++) pixels[y * BLOCK + x] = clip(128 + row[x]);
    }
    return true;
}
#endif

typedef enum { IDCT_SCALAR, IDCT_DC_ONLY, IDCT_PIE, IDCT_WIDE } idct_path_t;

static idct_path_t idct_block(const int16_t *coef, const uint8_t *quant,
                              uint8_t *pixels, bool use_pie) {
    unsigned i = 1;
    while (i < COEFS && !coef[i]) i++;
    if (i == COEFS) {
        const int32_t dc = basis[0][0];
        const int32_t first = (coef[0] * quant[0] * dc + 128) >> 8;
        memset(pixels, clip(128 + ((first * dc + 128) >> 8)), COEFS);
        return IDCT_DC_ONLY;
    }
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE
    if (use_pie && idct_pie(coef, quant, pixels)) return IDCT_PIE;
#endif
    idct_scalar(coef, quant, pixels);
    return use_pie ? IDCT_WIDE : IDCT_SCALAR;
}

#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
static pjpg_detail_probe_t idct_probe;
static bool idct_use_pie = true;

void pjpg_detail_probe_reset(bool use_pie) {
    idct_use_pie = use_pie;
    idct_probe = (pjpg_detail_probe_t){0};
}

pjpg_detail_probe_t pjpg_detail_probe_read(void) {
    return idct_probe;
}
#endif

static void idct(const int16_t *coef, const uint8_t *quant, uint8_t *pixels) {
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
    const uint32_t start = esp_cpu_get_cycle_count();
    const idct_path_t path = idct_block(coef, quant, pixels, idct_use_pie);
    idct_probe.cycles += esp_cpu_get_cycle_count() - start;
    idct_probe.blocks++;
    idct_probe.dc_only += path == IDCT_DC_ONLY;
    idct_probe.pie += path == IDCT_PIE;
    idct_probe.wide += path == IDCT_WIDE;
#elif defined(CONFIG_KOBAKO_EPUB_JPEG_PIE)
    (void)idct_block(coef, quant, pixels, true);
#else
    (void)idct_block(coef, quant, pixels, false);
#endif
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
                    else color_pixel(p, lum, channels[1][k], channels[2][k]);
                }
            }
            if (!tile(output, left - crop.x, top - crop.y, w, h, rgb)) return PJPG_ABORTED;
        }
    }
    return PJPG_OK;
}

typedef struct {
    unsigned cols, rows, padded, first, visible;
    uint64_t *presence;
    int16_t *coeff;
} chroma_strip_t;

static int16_t *strip_coeff(chroma_strip_t *s, unsigned x, unsigned y) {
    if (x < s->first || x - s->first >= s->visible) return NULL;
    return s->coeff + (y * s->visible + x - s->first) * COEFS;
}

// Scan orders differ when luma uses multiple blocks per MCU. Keep one MCU
// row, with full coefficients only for visible columns. Outside the crop
// only nonzero positions are needed to consume refinement bits correctly.
static bool chroma_scan(detail_t *d, scan_t *s, chroma_strip_t strips[COMPONENTS],
                         unsigned row, unsigned mcu_cols, unsigned *decoded) {
    if (s->count == 1) {
        unsigned c = s->component[0];
        chroma_strip_t *p = &strips[c];
        for (unsigned dy = 0; dy < d->v[c]; dy++) {
            unsigned y = row * d->v[c] + dy;
            if (y >= p->rows) break;
            for (unsigned x = 0; x < p->cols; x++) {
                if (!restart_block(d, s, y * p->cols + x)) return false;
                int16_t *coef = strip_coeff(p, x, dy);
                if (s->ss) {
                    if (!ac_block(d, s, coef, p->presence + dy * p->padded + x)) return false;
                } else if (!dc_block(d, s, 0, coef)) return false;
                (*decoded)++;
            }
        }
        return true;
    }
    for (unsigned x = 0; x < mcu_cols; x++) {
        if (!restart_block(d, s, row * mcu_cols + x)) return false;
        for (unsigned j = 0; j < s->count; j++) {
            unsigned c = s->component[j];
            for (unsigned dy = 0; dy < d->v[c]; dy++)
                for (unsigned dx = 0; dx < d->h[c]; dx++)
                    if (!dc_block(d, s, j, strip_coeff(&strips[c], x * d->h[c] + dx, dy)))
                        return false;
        }
        (*decoded)++;
    }
    return true;
}

static uint8_t subsample(const uint8_t *samples, unsigned hor, unsigned x, unsigned y) {
    unsigned block = y / BLOCK * hor + x / BLOCK;
    return samples[block * COEFS + y % BLOCK * BLOCK + x % BLOCK];
}

static bool write_chroma_mcu(detail_t *d, chroma_strip_t strips[COMPONENTS],
                              unsigned col, unsigned row, pjpg_crop crop,
                              pjpg_tile_fn tile, void *output) {
    const unsigned mcu_w = BLOCK * d->max_h, mcu_h = BLOCK * d->max_v;
    unsigned x = col * mcu_w, y = row * mcu_h;
    unsigned left = x < crop.x ? crop.x : x, top = y < crop.y ? crop.y : y;
    unsigned end_x = crop.x + crop.width, end_y = crop.y + crop.height;
    unsigned w = (x + mcu_w < end_x ? x + mcu_w : end_x) - left;
    unsigned h = (y + mcu_h < end_y ? y + mcu_h : end_y) - top;
    uint8_t pixels[COMPONENTS][4 * COEFS], rgb[16 * 16 * 3];
    for (unsigned c = 0; c < d->components; c++) {
        for (unsigned dy = 0; dy < d->v[c]; dy++) {
            for (unsigned dx = 0; dx < d->h[c]; dx++) {
                const int16_t *coef = strip_coeff(&strips[c], col * d->h[c] + dx, dy);
                idct(coef, d->quant[d->quant_sel[c]], pixels[c] + COEFS * (dy * d->h[c] + dx));
            }
        }
    }
    uint8_t *out = rgb;
    for (unsigned dy = 0; dy < h; dy++) {
        for (unsigned dx = 0; dx < w; dx++, out += 3) {
            int value[COMPONENTS];
            for (unsigned c = 0; c < COMPONENTS; c++)
                value[c] = subsample(pixels[c], d->h[c],
                                     (left - x + dx) * d->h[c] / d->max_h,
                                     (top - y + dy) * d->v[c] / d->max_v);
            color_pixel(out, value[0], value[1], value[2]);
        }
    }
    return tile(output, left - crop.x, top - crop.y, w, h, rgb);
}

static pjpg_status render_chroma(detail_t *d, pjpg_crop crop, pjpg_tile_fn tile, void *output,
                                unsigned *decoded) {
    const unsigned mcu_w = BLOCK * d->max_h, mcu_h = BLOCK * d->max_v;
    const unsigned cols = (d->width + mcu_w - 1) / mcu_w;
    const unsigned from = crop.x / mcu_w, to = (crop.x + crop.width + mcu_w - 1) / mcu_w;
    const unsigned bottom = (crop.y + crop.height + mcu_h - 1) / mcu_h;
    chroma_strip_t strips[COMPONENTS] = {0};
    pjpg_status result = PJPG_OK;
    for (unsigned c = 0; c < COMPONENTS; c++) {
        chroma_strip_t *p = &strips[c];
        p->cols = (d->width * d->h[c] + mcu_w - 1) / mcu_w;
        p->rows = (d->height * d->v[c] + mcu_h - 1) / mcu_h;
        p->padded = cols * d->h[c];
        p->first = from * d->h[c];
        p->visible = (to - from) * d->h[c];
        p->coeff = malloc(p->visible * d->v[c] * COEFS * sizeof(*p->coeff));
        p->presence = malloc(p->padded * d->v[c] * sizeof(*p->presence));
        if (!p->coeff || !p->presence) { result = PJPG_ABORTED; break; }
    }
    if (result == PJPG_OK) {
        const unsigned first = seek_row(d, crop.y / mcu_h);
        for (unsigned row = first; row < bottom && result == PJPG_OK; row++) {
            save_checkpoint(d, row);
            for (unsigned c = 0; c < COMPONENTS; c++) {
                chroma_strip_t *p = &strips[c];
                memset(p->coeff, 0, p->visible * d->v[c] * COEFS * sizeof(*p->coeff));
                memset(p->presence, 0, p->padded * d->v[c] * sizeof(*p->presence));
            }
            for (unsigned i = 0; i < d->scans; i++) {
                if (!chroma_scan(d, &d->scan[i], strips, row, cols, decoded)) {
                    result = PJPG_INVALID;
                    break;
                }
            }
            if (result != PJPG_OK || row < crop.y / mcu_h) continue;
            for (unsigned col = from; col < to; col++) {
                if (!write_chroma_mcu(d, strips, col, row, crop, tile, output)) {
                    result = PJPG_ABORTED;
                    break;
                }
            }
        }
    }
    for (unsigned c = 0; c < COMPONENTS; c++) {
        free(strips[c].presence);
        free(strips[c].coeff);
    }
    return result;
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
        unsigned mcu_h = BLOCK * d->max_v;
        unsigned rows = (d->height + mcu_h - 1) / mcu_h;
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
    if (image->max_h != 1 || image->max_v != 1)
        return render_chroma(image, crop, tile, output, decoded);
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


typedef struct {
    pjpg_read_fn read;
    void *source;
    uint32_t offset;
} gray_input_t;

static size_t gray_read_at(void *context, uint32_t offset, uint8_t *out, size_t size) {
    gray_input_t *input = context;
    if (offset != input->offset) return 0;
    size_t got = input->read(input->source, out, size);
    input->offset += got;
    return got;
}

static pjpg_status gray_header(detail_t *d, unsigned *ac) {
    if (word(d) != 0xffd8 || byte(d, &d->index) != 255) return PJPG_INVALID;
    int m = marker(d, &d->index);
    while (m > 0 && m != 217) {
        int size = word(d);
        if (size < 2) return PJPG_INVALID;
        unsigned len = (unsigned)size - 2;
        if (m == 0xc0) {
            pjpg_status rc = detail_frame(d, len);
            if (rc != PJPG_OK) return rc;
            if (d->components != 1) return PJPG_UNSUPPORTED;
        } else if (m == 0xdb) {
            if (!quant_tables(d, len)) return PJPG_INVALID;
        } else if (m == 0xc4) {
            if (!huffman_tables(d, len)) return PJPG_INVALID;
        } else if (m == 0xdd) {
            if (len != 2) return PJPG_INVALID;
            int interval = word(d);
            if (interval < 0) return PJPG_INVALID;
            d->restart = (unsigned)interval;
        } else if (m == 0xda) {
            if (len != 6 || d->components != 1 || byte(d, &d->index) != 1 ||
                byte(d, &d->index) != d->ids[0]) return PJPG_INVALID;
            int selectors = byte(d, &d->index);
            if (selectors < 0 || (selectors >> 4) >= TABLES || (selectors & 15) >= TABLES ||
                byte(d, &d->index) != 0 || byte(d, &d->index) != 63 ||
                byte(d, &d->index) != 0 || !d->quant[d->quant_sel[0]][0]) return PJPG_INVALID;
            scan_t *s = &d->scan[0];
            s->table[0] = d->current[0][selectors >> 4];
            *ac = d->current[1][selectors & 15];
            if (!s->table[0] || !*ac) return PJPG_INVALID;
            s->input = d->index;
            s->restart = d->restart;
            s->ss = 1;
            s->se = 63;
            return PJPG_OK;
        } else {
            if (m >= 0xc0 && m <= 0xcf) return PJPG_UNSUPPORTED;
            for (unsigned i = 0; i < len; i++)
                if (byte(d, &d->index) < 0) return PJPG_INVALID;
        }
        if (byte(d, &d->index) != 255) return PJPG_INVALID;
        m = marker(d, &d->index);
    }
    return PJPG_INVALID;
}

static pjpg_status gray_pixels(detail_t *d, unsigned ac, pjpg_crop view, bool preview,
                               pjpg_tile_fn tile, void *output, unsigned *decoded) {
    scan_t *s = &d->scan[0];
    unsigned right = view.x + view.width, bottom = view.y + view.height;
    const unsigned step = preview ? 1 : BLOCK;
    const unsigned cols = (d->width + BLOCK - 1) / BLOCK;
    unsigned index = 0;
    for (unsigned y = 0; y < bottom; y += step) {
        for (unsigned col = 0; col < cols; col++) {
            unsigned x = col * step;
            if (y + step >= bottom && x >= right) return PJPG_OK;
            int16_t coeff[COEFS] = {0};
            if (!restart_block(d, s, index++) || !dc_block(d, s, 0, coeff)) return PJPG_INVALID;
            unsigned dc = s->table[0];
            s->table[0] = (uint8_t)ac;
            bool success = ac_block(d, s, coeff, NULL);
            s->table[0] = (uint8_t)dc;
            if (!success) return PJPG_INVALID;
            if (decoded) (*decoded)++;
            if (preview) {
                uint8_t gray = clip(128 + ((coeff[0] * d->quant[d->quant_sel[0]][0] + 4) >> 3));
                const uint8_t pixel[3] = {gray, gray, gray};
                if (!tile(output, x, y, 1, 1, pixel)) return PJPG_ABORTED;
                continue;
            }
            if (x >= right || x + BLOCK <= view.x || y + BLOCK <= view.y) continue;
            unsigned left = x < view.x ? view.x : x, top = y < view.y ? view.y : y;
            unsigned w = (x + BLOCK < right ? x + BLOCK : right) - left;
            unsigned h = (y + BLOCK < bottom ? y + BLOCK : bottom) - top;
            uint8_t block[COEFS], rgb[COEFS * 3];
            idct(coeff, d->quant[d->quant_sel[0]], block);
            uint8_t *p = rgb;
            for (unsigned dy = 0; dy < h; dy++)
                for (unsigned dx = 0; dx < w; dx++, p += 3)
                    p[0] = p[1] = p[2] = block[(top - y + dy) * BLOCK + left - x + dx];
            if (!tile(output, left - view.x, top - view.y, w, h, rgb)) return PJPG_ABORTED;
        }
    }
    return PJPG_OK;
}

pjpg_status epub_gray_baseline(pjpg_read_fn read, void *source, const pjpg_crop *crop,
                                pjpg_tile_fn tile, void *output, pjpg_info *info,
                                unsigned *decoded) {
    *info = (pjpg_info){0};
    if (decoded) *decoded = 0;
    detail_t *d = calloc(1, sizeof(*d));
    if (!d) return PJPG_ABORTED;
    gray_input_t input = {.read = read, .source = source};
    d->read = gray_read_at;
    d->source = &input;
    d->index.end = UINT32_MAX;
    unsigned ac = 0;
    pjpg_status rc = gray_header(d, &ac);
    if (rc == PJPG_OK) {
        unsigned w = crop ? d->width : (d->width + 7) / 8;
        unsigned h = crop ? d->height : (d->height + 7) / 8;
        pjpg_crop view = crop ? *crop : (pjpg_crop){0, 0, w, h};
        if (view.x >= w || view.y >= h || !view.width || !view.height) rc = PJPG_INVALID;
        else {
            if (view.width > w - view.x) view.width = w - view.x;
            if (view.height > h - view.y) view.height = h - view.y;
            *info = (pjpg_info){.width=d->width, .height=d->height, .preview_width=view.width,
                                .preview_height=view.height, .decoder_buffers=sizeof(*d)};
            rc = gray_pixels(d, ac, view, !crop, tile, output, decoded);
            info->consumed_bytes = position(&d->scan[0].input);
        }
    }
    free(d);
    return rc;
}
