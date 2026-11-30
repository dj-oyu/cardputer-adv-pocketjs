#include "epub_resample.h"

#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
#include "esp_cpu.h"
#endif

enum { MCU_SIDE = 16, RGB_BYTES = 3 };

struct epub_resample {
    uint32_t *sums[MCU_SIDE + 1];
    uint16_t *pixels;
    uint16_t *sample_x;
    epub_image_line_fn line;
    void *context;
    unsigned sw, sh, dw, dh, rows, tile_rows, sent;
    uint32_t norm, reciprocal;
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
    epub_resample_mode_t mode;
    epub_resample_stats_t stats;
#endif
};

static unsigned ceil_div(unsigned n, unsigned d) {
    return n / d + (n % d != 0);
}

epub_resample_t *epub_resample_open(unsigned sw, unsigned sh, unsigned dw, unsigned dh,
                                     unsigned tile_rows, bool area,
                                     epub_image_line_fn line, void *context) {
    if (!sw || !sh || sw > UINT16_MAX || sh > UINT16_MAX || dw > 320 || dh > 240 ||
        !dw || !dh || !tile_rows || tile_rows > MCU_SIDE || !line ||
        (area && (dw > sw || dh > sh || sh > (UINT32_MAX / 255) / sw))) return NULL;
    epub_resample_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->sw = sw;
    s->sh = sh;
    s->dw = dw;
    s->dh = dh;
    s->tile_rows = tile_rows;
    s->rows = ceil_div(tile_rows * dh, sh) + 1;
    if (s->rows > dh) s->rows = dh;
    s->line = line;
    s->context = context;
    s->norm = sw * sh;
    if (area) s->reciprocal = UINT32_MAX / s->norm;
    s->pixels = malloc(dw * (area ? 1 : s->rows) * sizeof(*s->pixels));
    if (area && s->pixels) {
        for (unsigned i = 0; i < s->rows; i++) {
            s->sums[i] = calloc(dw * 3, sizeof(*s->sums[i]));
            if (!s->sums[i]) {
                epub_resample_close(s);
                return NULL;
            }
        }
    } else if (!area) s->sample_x = malloc(dw * sizeof(*s->sample_x));
    if (!s->pixels || (!area && !s->sample_x)) {
        epub_resample_close(s);
        return NULL;
    }
    if (s->sample_x) {
        for (unsigned x = 0; x < dw; x++) s->sample_x[x] = x * sw / dw;
    }
    return s;
}

static uint16_t rgb565(unsigned r, unsigned g, unsigned b) {
    return ((r & 0xf8u) << 8) | ((g & 0xfcu) << 3) | (b >> 3);
}

static unsigned nearest(epub_resample_t *s, unsigned x, unsigned y, unsigned w, unsigned h,
                         const uint8_t *rgb) {
    const unsigned left = ceil_div(x * s->dw, s->sw);
    const unsigned right = ceil_div((x + w) * s->dw, s->sw);
    const unsigned top = ceil_div(y * s->dh, s->sh);
    const unsigned bottom = ceil_div((y + h) * s->dh, s->sh);
    for (unsigned row = top; row < bottom; row++) {
        unsigned sy = row * s->sh / s->dh - y;
        uint16_t *dst = s->pixels + (row % s->rows) * s->dw + left;
        for (unsigned col = left; col < right; col++) {
            unsigned sx = s->sample_x[col] - x;
            const uint8_t *p = rgb + 3 * (sy * w + sx);
            *dst++ = rgb565(p[0], p[1], p[2]);
        }
    }
    return bottom;
}

#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
static void add_rgb(uint32_t *sum, const uint8_t *rgb, unsigned weight) {
    for (unsigned c = 0; c < 3; c++) sum[c] += rgb[c] * weight;
}

static void reference_row(const epub_resample_t *s, unsigned x, unsigned w, unsigned sy,
                          const uint8_t *rgb) {
    const unsigned vy = sy * s->dh;
    const unsigned row = vy / s->sh;
    unsigned h1 = s->sh - vy % s->sh;
    if (h1 > s->dh) h1 = s->dh;
    const unsigned h2 = s->dh - h1;
    uint32_t *first = s->sums[row % s->rows];
    uint32_t *second = s->sums[(row + 1) % s->rows];
    for (unsigned col = x, vx = x * s->dw; col < x + w; col++, vx += s->dw, rgb += 3) {
        const unsigned dx = vx / s->sw;
        unsigned w1 = s->sw - vx % s->sw;
        if (w1 > s->dw) w1 = s->dw;
        const unsigned w2 = s->dw - w1;
        add_rgb(first + dx * 3, rgb, w1 * h1);
        if (w2) add_rgb(first + (dx + 1) * 3, rgb, w2 * h1);
        if (h2) {
            add_rgb(second + dx * 3, rgb, w1 * h2);
            if (w2) add_rgb(second + (dx + 1) * 3, rgb, w2 * h2);
        }
    }
}
#endif

#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE
// An MCU has at most 16 rows, so an unweighted byte-column sum is at most
// 4080. Signed 16-bit saturated addition is exact for this range.
static __attribute__((noinline))
void sum_mcu_pie(const uint8_t *input, unsigned rows, uint16_t *output) {
    __asm__ volatile(
        "ee.zero.q q0\n"
        "ee.zero.q q1\n"
        "ee.zero.q q2\n"
        "ee.zero.q q3\n"
        "ee.zero.q q4\n"
        "ee.zero.q q5\n"
        "loopgtz %[rows], 1f\n"
        "ee.vld.128.ip q6, %[input], 16\n"
        "ee.zero.q q7\n"
        "ee.vzip.8 q6, q7\n"
        "ee.vadds.s16 q0, q0, q6\n"
        "ee.vadds.s16 q1, q1, q7\n"
        "ee.vld.128.ip q6, %[input], 16\n"
        "ee.zero.q q7\n"
        "ee.vzip.8 q6, q7\n"
        "ee.vadds.s16 q2, q2, q6\n"
        "ee.vadds.s16 q3, q3, q7\n"
        "ee.vld.128.ip q6, %[input], 16\n"
        "ee.zero.q q7\n"
        "ee.vzip.8 q6, q7\n"
        "ee.vadds.s16 q4, q4, q6\n"
        "ee.vadds.s16 q5, q5, q7\n"
        "1:\n"
        "ee.vst.128.ip q0, %[output], 16\n"
        "ee.vst.128.ip q1, %[output], 16\n"
        "ee.vst.128.ip q2, %[output], 16\n"
        "ee.vst.128.ip q3, %[output], 16\n"
        "ee.vst.128.ip q4, %[output], 16\n"
        "ee.vst.128.ip q5, %[output], 16\n"
        : [input] "+&a"(input), [output] "+&a"(output)
        : [rows] "a"(rows)
        : "memory");
}
#endif

static void sum_columns(epub_resample_t *s, const uint8_t *input, unsigned rows,
                        unsigned stride, unsigned bytes, uint16_t *sum) {
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE
    bool pie = stride == MCU_SIDE * RGB_BYTES && bytes == stride && rows > 1;
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
    pie &= s->mode == EPUB_RESAMPLE_PIE;
#endif
    if (pie) {
        _Alignas(16) uint8_t aligned[MCU_SIDE * MCU_SIDE * RGB_BYTES];
        if ((uintptr_t)input & 15u) {
            memcpy(aligned, input, rows * stride);
            input = aligned;
        }
        sum_mcu_pie(input, rows, sum);
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
        s->stats.pie_spans++;
#endif
        return;
    }
#endif
    (void)s;
    memset(sum, 0, bytes * sizeof(*sum));
    for (unsigned y = 0; y < rows; y++) {
        const uint8_t *row = input + y * stride;
        for (unsigned c = 0; c < bytes; c++) sum[c] += row[c];
    }
}

static unsigned min_unsigned(unsigned a, unsigned b) {
    return a < b ? a : b;
}

// Factor the exact area weights into a vertical column sum and a horizontal
// contribution. Apply the fractional boundary weights before rounding.
static void area_tile(epub_resample_t *s, unsigned x, unsigned y, unsigned w, unsigned h,
                      const uint8_t *rgb, unsigned stride) {
    const unsigned first = y * s->dh, last = (y + h) * s->dh;
    const unsigned start = x * s->dw, start_col = start / s->sw, start_rem = start % s->sw;
    const unsigned bytes = w * RGB_BYTES;
    for (unsigned dy = first / s->sh; dy * s->sh < last; dy++) {
        const unsigned cell = dy * s->sh;
        const unsigned lo = cell > first ? cell : first;
        const unsigned hi = min_unsigned(cell + s->sh, last);
        const unsigned phase = lo % s->dh;
        const unsigned head = phase ? min_unsigned(s->dh - phase, hi - lo) : 0;
        const unsigned body = hi - lo - head;
        const unsigned full_rows = body / s->dh, tail = body % s->dh;
        const unsigned source_row = lo / s->dh - y;
        const unsigned full_start = source_row + (head != 0);
        const uint8_t *top = rgb + source_row * stride;
        const uint8_t *middle = full_rows ? rgb + full_start * stride : top;
        const uint8_t *bottom = tail ? rgb + (full_start + full_rows) * stride : top;
        _Alignas(16) uint16_t columns[MCU_SIDE * RGB_BYTES];
        sum_columns(s, middle, full_rows, stride, bytes, columns);
        uint32_t *sum = s->sums[dy % s->rows] + start_col * RGB_BYTES;
        unsigned rem = start_rem;
        for (unsigned i = 0; i < bytes; i += RGB_BYTES) {
            const unsigned left = min_unsigned(s->sw - rem, s->dw);
            const unsigned right = s->dw - left;
            for (unsigned c = 0; c < RGB_BYTES; c++) {
                unsigned value = columns[i + c] * s->dh;
                if (head) value += top[i + c] * head;
                if (tail) value += bottom[i + c] * tail;
                sum[c] += value * left;
                if (right) sum[c + RGB_BYTES] += value * right;
            }
            rem += s->dw;
            if (rem >= s->sw) {
                rem -= s->sw;
                sum += RGB_BYTES;
            }
        }
    }
}

static unsigned area_channel(uint32_t sum, uint32_t divisor, uint32_t reciprocal,
                             uint32_t half) {
    // The high product underestimates the quotient by at most one. A second
    // threshold handles round-to-nearest without overflowing sum + half.
    const uint32_t q = (uint32_t)(((uint64_t)sum * reciprocal) >> 32);
    const uint32_t rest = sum - q * divisor;
    return q + (rest >= half) + (rest >= divisor + half);
}

static const uint16_t *scaled_line(epub_resample_t *s) {
    const unsigned slot = s->sent % s->rows;
    if (!s->sums[0]) return s->pixels + slot * s->dw;
    uint32_t *sum = s->sums[slot];
    const uint32_t half = (s->norm + 1) / 2;
    for (unsigned x = 0; x < s->dw; x++) {
        const uint32_t *p = sum + 3 * x;
        s->pixels[x] = rgb565(area_channel(p[0], s->norm, s->reciprocal, half),
                              area_channel(p[1], s->norm, s->reciprocal, half),
                              area_channel(p[2], s->norm, s->reciprocal, half));
    }
    memset(sum, 0, s->dw * 3 * sizeof(*sum));
    return s->pixels;
}

int epub_resample_tile(void *context, unsigned x, unsigned y, unsigned w, unsigned h,
                       const uint8_t *rgb) {
    epub_resample_t *s = context;
    if (!w || !h || h > s->tile_rows || x >= s->sw || y >= s->sh ||
        w > s->sw - x || h > s->sh - y) return 0;
    unsigned completed;
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
    uint32_t start = esp_cpu_get_cycle_count();
#endif
    if (s->sums[0]) {
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
        if (s->mode == EPUB_RESAMPLE_REFERENCE) {
            for (unsigned row = 0; row < h; row++)
                reference_row(s, x, w, y + row, rgb + w * row * 3);
        } else
#endif
        for (unsigned col = 0; col < w; col += MCU_SIDE)
            area_tile(s, x + col, y, min_unsigned(w - col, MCU_SIDE), h,
                      rgb + col * RGB_BYTES, w * RGB_BYTES);
        completed = (y + h) * s->dh / s->sh;
    } else completed = nearest(s, x, y, w, h, rgb);
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
    s->stats.cycles += esp_cpu_get_cycle_count() - start;
#endif
    if (x + w == s->sw) {
        for (; s->sent < completed; s->sent++) {
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
            start = esp_cpu_get_cycle_count();
#endif
            const uint16_t *line = scaled_line(s);
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
            s->stats.cycles += esp_cpu_get_cycle_count() - start;
#endif
            if (!s->line(s->context, s->sent, line)) return 0;
        }
    }
    return 1;
}

bool epub_resample_done(const epub_resample_t *s) {
    return s && s->sent == s->dh;
}

void epub_resample_close(epub_resample_t *s) {
    if (!s) return;
    if (s->sums[0])
        for (unsigned i = 0; i < s->rows; i++) free(s->sums[i]);
    free(s->pixels);
    free(s->sample_x);
    free(s);
}

#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
void epub_resample_set_mode(epub_resample_t *s, epub_resample_mode_t mode) {
    s->mode = mode;
}

epub_resample_stats_t epub_resample_stats(const epub_resample_t *s) {
    return s ? s->stats : (epub_resample_stats_t){0};
}
#endif
