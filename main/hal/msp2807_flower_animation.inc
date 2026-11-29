/* Wire-order RGB565 spans for the flower silhouettes and drifting petals. */
enum {
    BLOOM_PETALS = 9, DRIFT_PETALS = 7, RAIN_MARKS = 24, SKY_LEVELS = 64,
    CHORD_STEPS = 128,
};

typedef struct {
    int x, y, y_span, slope_q8, half_width_q8, inverse_height_q8;
    uint16_t color;
} flower_shape;

typedef struct { int x, y, tail; } rain_mark;
static struct {
    flower_shape bloom[BLOOM_PETALS], drifting[DRIFT_PETALS], leaves[3], core;
    rain_mark rain[RAIN_MARKS];
    uint32_t sky[2][SKY_LEVELS];
    uint8_t light_x[WIDTH / 4], light_y[HEIGHT], chord[CHORD_STEPS + 1];
    int x, y;
} garden;

static inline __attribute__((always_inline)) int garden_abs(int n)
{
    return n < 0 ? -n : n;
}

static int garden_wave(unsigned phase)
{
    const unsigned x = phase & 127u;
    const int curve = x * (128 - x) / 64;
    return phase & 128u ? -curve : curve;
}

static inline __attribute__((always_inline)) uint16_t garden_rgb(unsigned r, unsigned g, unsigned b)
{
    return ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3);
}

static inline __attribute__((always_inline)) void garden_pixel(int x, uint16_t color)
{
    if ((unsigned)x >= WIDTH) return;
    line_pixels[2 * x] = color >> 8;
    line_pixels[2 * x + 1] = color;
}

static unsigned garden_sqrt(unsigned n)
{
    unsigned root = 0;
    for (unsigned bit = 1 << 11; bit; bit >>= 1) {
        const unsigned next = root | bit;
        if (next * next <= n) root = next;
    }
    return root;
}

static uint32_t packed_pair(uint16_t left, uint16_t right)
{
    return (left >> 8) | ((left & 255u) << 8) |
           ((uint32_t)(right >> 8) << 16) | ((right & 255u) << 24);
}

static void garden_init(void)
{
    for (int u = 0; u <= CHORD_STEPS; ++u) {
        garden.chord[u] = garden_sqrt(CHORD_STEPS * CHORD_STEPS - u * u);
    }
    for (int i = 0; i < WIDTH / 4; ++i) {
        const int dx = 4 * i + 2 - 125;
        garden.light_x[i] = 63 - dx * dx / 680;
    }
    for (int y = 0; y < HEIGHT; ++y) {
        const int dy = y - 111;
        garden.light_y[y] = 63 - dy * dy / 320;
    }
    for (unsigned light = 0; light < SKY_LEVELS; ++light) {
        const unsigned r = 12 + light * 3 / 5;
        const unsigned g = 26 + light * 4 / 3;
        const unsigned b = 38 + light * 6 / 5;
        garden.sky[0][light] = packed_pair(garden_rgb(r, g, b), garden_rgb(r + 4, g + 2, b + 4));
        garden.sky[1][light] = packed_pair(garden_rgb(r + 6, g + 3, b + 6), garden_rgb(r + 2, g + 1, b + 2));
    }
}

static void set_flower_shape(flower_shape *shape, int x, int y, unsigned angle,
                             int length, int width, uint16_t color)
{
    const int c = garden_wave(angle + 64), s = garden_wave(angle);
    /* Projection of the rotated ellipse onto a horizontal scanline. */
    const int height2 = (length * s) * (length * s) + (width * c) * (width * c);
    const int height_q6 = garden_sqrt(height2);
    *shape = (flower_shape) {
        .x = x, .y = y,
        .y_span = height_q6 / 64,
        .slope_q8 = (length * length - width * width) * c * s * 256 / height2,
        .half_width_q8 = length * width * (c * c + s * s) * 4 / height_q6,
        .inverse_height_q8 = CHORD_STEPS * 64 * 256 / height_q6,
        .color = color,
    };
}

static int stem_x(int y)
{
    const int dy = y - garden.y;
    return garden.x + dy / 8 + dy * dy / 650;
}

static void garden_prepare(uint64_t elapsed_us)
{
    const unsigned tick = elapsed_us / 50000;
    garden.x = 102 + garden_wave(tick / 2 + 19) / 7;
    garden.y = 115 + garden_wave(tick / 3 + 8) / 19;
    const int tilt = garden_wave(tick / 2 + 22) / 8;
    const uint16_t flower = garden_rgb(39, 20, 36), leaf = garden_rgb(13, 29, 33);
    set_flower_shape(&garden.core, garden.x, garden.y, 0, 14, 13, flower);
    for (unsigned i = 0; i < BLOOM_PETALS; ++i) {
        const unsigned angle = 9 + i * 256 / BLOOM_PETALS + tilt;
        const int spread = 24 + (i * 7 % 5);
        const int x = garden.x + garden_wave(angle + 64) * spread / 64;
        const int y = garden.y + garden_wave(angle) * (spread - 3) / 64;
        set_flower_shape(&garden.bloom[i], x, y, angle, 19 + i % 4, 9 + i % 3, flower);
    }

    for (unsigned i = 0; i < DRIFT_PETALS; ++i) {
        const int y = (elapsed_us / (53000 + i * 7700) + i * 47 + 23) % (HEIGHT + 64);
        const int x = 157 + (int)i * 23 + garden_wave(tick + i * 43) / 3 + (y - 130) / 7;
        const unsigned angle = 12 + tick * (1 + i % 2) + i * 51;
        const int width = 2 + garden_abs(garden_wave(angle * 2 + 13)) / 12;
        const unsigned light = (i * 17) % 42;
        const uint16_t red = garden_rgb(126 + light, 43 + light / 2, 60 + light / 2);
        set_flower_shape(&garden.drifting[i], x, y - 30, angle, 9 + i % 4, width, red);
    }

    const int y = garden.y;
    set_flower_shape(&garden.leaves[0], stem_x(y + 66) - 21, y + 64, 140, 26, 7, leaf);
    set_flower_shape(&garden.leaves[1], stem_x(y + 79) + 19, y + 66, 230, 28, 9, leaf);
    set_flower_shape(&garden.leaves[2], stem_x(y + 103) - 19, y + 98, 140, 25, 8, leaf);
    for (unsigned i = 0; i < RAIN_MARKS; ++i) {
        const unsigned seed = (i * 2654435761u) >> 8;
        const unsigned step = tick * (3 + i % 3);
        garden.rain[i] = (rain_mark) {
            .x = (int)((seed + step / 8) % (WIDTH + 32)) - 12,
            .y = (int)((seed / 401 + step) % (HEIGHT + 26)) - 15,
            .tail = 4 + i % 10
        };
    }
}

static void paint_garden_sky(int y)
{
    const unsigned vertical = garden.light_y[y];
    for (unsigned x = 0; x < WIDTH / 4; ++x) {
        const unsigned light = (garden.light_x[x] * vertical + 32) >> 6;
        const uint32_t color = garden.sky[y & 1][light];
        animation_line.pairs[2 * x] = color;
        animation_line.pairs[2 * x + 1] = color;
    }
    for (unsigned i = 0; i < RAIN_MARKS; ++i) {
        const rain_mark *drop = &garden.rain[i];
        const int tail = drop->y - y;
        if (tail < 0 || tail > drop->tail) continue;
        const unsigned light = 47 + drop->tail - tail;
        garden_pixel(drop->x - tail / 4, garden_rgb(light * 2 / 3, light + 16, light + 22));
    }
}

static void shade_edge(int x, uint16_t color, unsigned opacity)
{
    if ((unsigned)x >= WIDTH || !opacity) return;
    const unsigned old = (line_pixels[2 * x] << 8) | line_pixels[2 * x + 1];
    const unsigned keep = 256 - opacity;
    const unsigned r = ((color >> 11) * opacity + (old >> 11) * keep + 128) >> 8;
    const unsigned g = (((color >> 5) & 63) * opacity + ((old >> 5) & 63) * keep + 128) >> 8;
    const unsigned b = ((color & 31) * opacity + (old & 31) * keep + 128) >> 8;
    garden_pixel(x, (r << 11) | (g << 5) | b);
}

static void paint_span(int left, int right, uint16_t color)
{
    if (left >= WIDTH * 256 || right <= 0 || right <= left) return;

    const int first = left >> 8, last = right >> 8;
    if (first == last) {
        shade_edge(first, color, right - left);
        return;
    }
    shade_edge(first, color, 256 - (left & 255));
    shade_edge(last, color, right & 255);
    int x = first < 0 ? 0 : first + 1;
    const int end = last < WIDTH ? last : WIDTH;
    if (x < end && (x & 1)) garden_pixel(x++, color);
    const uint32_t pair = packed_pair(color, color);
    for (; x + 1 < end; x += 2) animation_line.pairs[x / 2] = pair;
    if (x < end) garden_pixel(x, color);
}

static void paint_shape(const flower_shape *shape, int y)
{
    const int dy = y - shape->y;
    const int distance = garden_abs(dy);
    if (distance > shape->y_span) return;
    const unsigned step = distance * shape->inverse_height_q8 >> 8;
    const int radius = shape->half_width_q8 * garden.chord[step] / CHORD_STEPS;
    const int middle = shape->x * 256 + shape->slope_q8 * dy;
    paint_span(middle - radius, middle + radius, shape->color);
}

static void paint_flower_line(int y)
{
    paint_garden_sky(y);
    if (y >= garden.y) {
        const int x = stem_x(y);
        const uint16_t stem = garden_rgb(13, 29, 33);
        garden_pixel(x - 1, stem);
        garden_pixel(x, stem);
        garden_pixel(x + 1, stem);
    }
    for (unsigned i = 0; i < sizeof(garden.leaves) / sizeof(garden.leaves[0]); ++i) {
        paint_shape(&garden.leaves[i], y);
    }
    for (unsigned i = 0; i < BLOOM_PETALS; ++i) paint_shape(&garden.bloom[i], y);
    paint_shape(&garden.core, y);
    for (unsigned i = 0; i < DRIFT_PETALS; ++i) paint_shape(&garden.drifting[i], y);
}
