/* The other launcher scenes share the flower's dithered sky and span renderer. */
enum { WATER_COLUMNS = WIDTH / 2, SKY_STARS = 39 };
enum { AURORA_RADIUS = 24, DISTANT_BLUR = 14, MIDDLE_BLUR = 9, FOREGROUND_BLUR = 5 };
enum { OCEAN_HORIZON = 126, OCEAN_LEVELS = 64, WAVE_PERIOD = 256 };
enum { MOON_X = 132, MOON_Y = 72, MOON_RADIUS = 9, MOON_HALO = 36, OCEAN_STARS = 53 };
enum { WAVE_MASK = WAVE_PERIOD - 1 };
typedef struct { int x, y; } scene_point;
typedef struct { int y0, y1, x_q8, step_q8; } scene_edge;
typedef struct {
    scene_edge edges[4];
    unsigned count;
    uint16_t color;
} scene_polygon;

static struct {
    uint32_t sky[2][SKY_LEVELS];
    uint8_t light_x[WIDTH / 4], light_y[HEIGHT];
    scene_point stars[OCEAN_STARS];
    int16_t water[3][WATER_COLUMNS], aurora[2][WATER_COLUMNS];
    uint8_t aurora_gain[2][WATER_COLUMNS];
    uint8_t aurora_alpha[2][AURORA_RADIUS + 1], water_alpha[DISTANT_BLUR * 2 + 1];
    uint32_t middle_water[MIDDLE_BLUR * 2 + 1], foreground_water[FOREGROUND_BLUR * 2 + 1];
    int water_top, sky_end, water_end;
    unsigned tick;
    flower_shape sun, hub;
    scene_polygon sail, foil;
    scene_edge spars[4];
} backdrop;

static struct {
    uint32_t palette[2][OCEAN_LEVELS];
    int8_t wave[WAVE_PERIOD];
    struct {
        uint16_t swell_step, chop_step, wind_step;
        uint16_t swell_phase_q8, chop_phase_q8, wind_phase_q8;
        uint16_t reflection_falloff;
        uint8_t ambient, contrast, reflection_width, reflection_gain;
    } row[HEIGHT - OCEAN_HORIZON];
    unsigned swell_time, chop_time, wind_time;
} ocean;

static unsigned gradient_weight(int dx, unsigned scale)
{
    const unsigned falloff = dx * dx / scale;
    return falloff < 63 ? 63 - falloff : 0;
}

static inline __attribute__((always_inline)) uint32_t split565(uint16_t color)
{
    // Keep five bits between channels for the blend weights, whose sum is 32.
    return ((uint32_t)(color & 0x07e0) << 16) | (color & 0xf81f);
}

static inline __attribute__((always_inline)) uint16_t mix565_weighted(uint16_t from, uint32_t weighted, unsigned inverse)
{
    const uint32_t mixed = ((split565(from) * inverse + weighted) >> 5) & 0x07e0f81f;
    return mixed | (mixed >> 16);
}

static uint16_t mix565(uint16_t from, uint16_t to, unsigned alpha)
{
    return mix565_weighted(from, split565(to) * alpha, 32 - alpha);
}

static inline __attribute__((always_inline)) void blend_scene_pair(unsigned x, uint16_t color, unsigned alpha)
{
    if (!alpha) return;
    const uint32_t pair = animation_line.pairs[x];
    const uint32_t weighted = split565(color) * alpha;
    const unsigned inverse = 32 - alpha;
    const uint16_t left = mix565_weighted(__builtin_bswap16(pair), weighted, inverse);
    const uint16_t right = mix565_weighted(__builtin_bswap16(pair >> 16), weighted, inverse);
    animation_line.pairs[x] = __builtin_bswap16(left) | ((uint32_t)__builtin_bswap16(right) << 16);
}

static unsigned smooth_alpha(unsigned x, unsigned extent)
{
    return (32 * x * x * (3 * extent - 2 * x) + extent * extent * extent / 2) /
           (extent * extent * extent);
}

static void prepare_level_blur(void)
{
    const uint16_t far = garden_rgb(17,56,63);
    const uint16_t middle = garden_rgb(9,37,50);
    const uint16_t near = garden_rgb(5,23,37);
    for (unsigned i = 0; i <= DISTANT_BLUR * 2; ++i) {
        backdrop.water_alpha[i] = smooth_alpha(i, DISTANT_BLUR * 2);
    }
    for (unsigned i = 0; i <= MIDDLE_BLUR * 2; ++i) {
        const uint16_t col = mix565(far, middle, smooth_alpha(i, MIDDLE_BLUR * 2));
        backdrop.middle_water[i] = packed_pair(col, col);
    }
    for (unsigned i = 0; i <= FOREGROUND_BLUR * 2; ++i) {
        const uint16_t col = mix565(middle, near, smooth_alpha(i, FOREGROUND_BLUR * 2));
        backdrop.foreground_water[i] = packed_pair(col, col);
    }
    for (unsigned i = 0; i <= AURORA_RADIUS; ++i) {
        backdrop.aurora_alpha[0][i] = smooth_alpha(AURORA_RADIUS - i, AURORA_RADIUS) * 3 / 4;
        backdrop.aurora_alpha[1][i] = i < 19 ? smooth_alpha(19 - i, 19) * 5 / 8 : 0;
    }
    for (int x = 0; x < WATER_COLUMNS; ++x) {
        backdrop.aurora_gain[0][x] = gradient_weight(x - 49, 180) / 2;
        backdrop.aurora_gain[1][x] = gradient_weight(x - 104, 200) / 2;
    }
}

static void prepare_ocean_surface(void)
{
    for (unsigned i = 0; i < WAVE_PERIOD; ++i) ocean.wave[i] = garden_wave(i);
    for (unsigned i = 0; i < OCEAN_LEVELS; ++i) {
        const unsigned r = 3 + i / 3 + i * i / 50;
        const unsigned g = 7 + i * 3 / 2 + i * i / 110;
        const unsigned b = 18 + i * 2 + i / 4;
        ocean.palette[0][i] = packed_pair(garden_rgb(r,g+1,b+1), garden_rgb(r+4,g+3,b+5));
        ocean.palette[1][i] = packed_pair(garden_rgb(r+5,g+3,b+6), garden_rgb(r+2,g,b+2));
    }
    for (unsigned d = 0; d < HEIGHT - OCEAN_HORIZON; ++d) {
        // Waves occupy fewer pixels as their distance along the surface increases.
        // Each Q8 phase wraps naturally after 256 steps.
        ocean.row[d].swell_phase_q8 = (uint16_t)((38000u << 8) / (d + 23));
        ocean.row[d].chop_phase_q8 = (uint16_t)((26500u << 8) / (d + 31));
        ocean.row[d].wind_phase_q8 = (uint16_t)((48000u << 8) / (d + 42));
        ocean.row[d].swell_step = 24000 / (d + 28);
        ocean.row[d].chop_step = 86000 / (d + 51);
        ocean.row[d].wind_step = 129000 / (d + 46);
        ocean.row[d].ambient = 4 + 220 / (d + 24);
        ocean.row[d].contrast = 4 + d / 12;
        // The reflection widens toward the viewer and peaks at the mirrored moon.
        const int mirror_dy = (int)d - (OCEAN_HORIZON - MOON_Y);
        const int gain = 44 - mirror_dy * mirror_dy / 74;
        const unsigned width = 6 + d / 5;
        ocean.row[d].reflection_width = gain > 0 ? width : 0;
        ocean.row[d].reflection_gain = gain > 0 ? gain : 0;
        ocean.row[d].reflection_falloff = (ocean.row[d].reflection_gain << 10) / (width * width);
    }
}

static void prepare_scene_gradient(void)
{
    if (animation_scene == MSP2807_FLOWER) return;
    static const struct {
        uint8_t base[3], lift[3];
        int x, y;
    } gradients[] = {
        [MSP2807_LEVEL_WAVE] = {{8,14,29}, {29,64,70}, 116,98},
        [MSP2807_OCEAN_STARS] = {{3,5,15}, {20,26,41}, MOON_X,108},
        [MSP2807_SOLAR_SAIL] = {{12,13,24}, {105,70,55}, 92,158},
    };
    for (unsigned x = 0; x < WIDTH / 4; ++x) {
        backdrop.light_x[x] = gradient_weight((int)(4 * x + 2) - gradients[animation_scene].x, 923);
    }
    for (int y = 0; y < HEIGHT; ++y) {
        backdrop.light_y[y] = gradient_weight(y - gradients[animation_scene].y, 460);
    }
    for (unsigned light = 0; light < SKY_LEVELS; ++light) {
        const unsigned r = gradients[animation_scene].base[0] + gradients[animation_scene].lift[0] * light / 63;
        const unsigned g = gradients[animation_scene].base[1] + gradients[animation_scene].lift[1] * light / 63;
        const unsigned b = gradients[animation_scene].base[2] + gradients[animation_scene].lift[2] * light / 63;
        backdrop.sky[0][light] = packed_pair(garden_rgb(r,g,b), garden_rgb(r+4,g+2,b+4));
        backdrop.sky[1][light] = packed_pair(garden_rgb(r+6,g+3,b+6), garden_rgb(r+2,g+1,b+2));
    }
    uint32_t rand = 0x98b62f71u;
    const unsigned stars = animation_scene == MSP2807_OCEAN_STARS ? OCEAN_STARS : SKY_STARS;
    for (unsigned i = 0; i < stars; ++i) {
        rand = rand * 1664525u + 1013904223u;
        backdrop.stars[i].x = (rand >> 8) % WIDTH;
        rand = rand * 1664525u + 1013904223u;
        backdrop.stars[i].y = 8 + (rand >> 8) % (animation_scene == MSP2807_SOLAR_SAIL ? 180 : 106);
    }
    if (animation_scene == MSP2807_LEVEL_WAVE) prepare_level_blur();
    if (animation_scene == MSP2807_OCEAN_STARS) prepare_ocean_surface();
}

static scene_edge make_edge(scene_point a, scene_point b)
{
    if (b.y < a.y) {
        const scene_point tmp = a;
        a = b;
        b = tmp;
    }
    return (scene_edge){a.y, b.y, a.x * 256, a.y == b.y ? 0 : (b.x - a.x) * 256 / (b.y - a.y)};
}

static void set_polygon(scene_polygon *poly, const scene_point *points, unsigned count, uint16_t color)
{
    poly->count = count;
    poly->color = color;
    for (unsigned i = 0; i < count; ++i) poly->edges[i] = make_edge(points[i], points[(i + 1) % count]);
}

static void prepare_sail(void)
{
    const unsigned tick = backdrop.tick;
    const int x = 155 + garden_wave(tick + 12) / 5;
    const int y = 106 + garden_wave(tick / 2 + 22) / 7;
    const int roll = garden_wave(tick + 50) / 6;
    const scene_point center = {x,y};
    const scene_point corners[] = {
        {x - 55, y + 3 + roll}, {x - 6 - roll, y - 42},
        {x + 55, y - 4 - roll}, {x + 5 + roll, y + 43},
    };
    set_polygon(&backdrop.sail, corners, 4, garden_rgb(20,22,31));
    const scene_point panel[] = {center, corners[0], corners[1]};
    set_polygon(&backdrop.foil, panel, 3, garden_rgb(61,43,47));
    for (unsigned i = 0; i < 4; ++i) backdrop.spars[i] = make_edge(center, corners[i]);
    set_flower_shape(&backdrop.sun, 88, 165, 0, 61, 61, 0);
    set_flower_shape(&backdrop.hub, x, y, 22, 7, 4, garden_rgb(83,73,76));
}

static void prepare_other_scene(uint64_t elapsed_us, int tilt_x)
{
    backdrop.tick = elapsed_us / 50000;
    if (animation_scene == MSP2807_SOLAR_SAIL) {
        prepare_sail();
        return;
    }
    if (animation_scene == MSP2807_OCEAN_STARS) {
        // Phase falls toward the foreground, so a phase advance brings wavefronts closer.
        const unsigned time = elapsed_us / 1000;
        ocean.swell_time = time * 9;
        ocean.chop_time = time * 12;
        ocean.wind_time = time * 11;
        return;
    }
    if (tilt_x < -180) tilt_x = -180;
    if (tilt_x > 180) tilt_x = 180;
    const unsigned tick = backdrop.tick;
    backdrop.water_top = HEIGHT;
    backdrop.sky_end = 0;
    backdrop.water_end = 0;
    for (int x = 0; x < WATER_COLUMNS; ++x) {
        const int tilt = tilt_x * (2 * x - WIDTH / 2) / 640;
        const int near = garden_wave(3 * x + 4 * tick);
        const int middle = garden_wave(2 * x - 3 * tick + 32);
        const int far = garden_wave(x + 2 * tick);
        const int top = 140 + tilt + middle / 11 + far / 13;
        backdrop.water[0][x] = top;
        backdrop.water[1][x] = top + 32 + near / 13;
        backdrop.water[2][x] = top + 69 + near / 9 - far / 8;
        if (top < backdrop.water_top) backdrop.water_top = top;
        const int sky_end = top + DISTANT_BLUR;
        const int water_end = backdrop.water[2][x] + FOREGROUND_BLUR;
        if (sky_end > backdrop.sky_end) backdrop.sky_end = sky_end;
        if (water_end > backdrop.water_end) backdrop.water_end = water_end;
        backdrop.aurora[0][x] = 72 - x / 5 + garden_wave(x * 2 + tick / 2) / 5;
        backdrop.aurora[1][x] = 42 + x / 4 + garden_wave(x * 2 - tick / 3 + 76) / 6;
    }
}

static void paint_ocean_star(scene_point star, unsigned i)
{
    const int slow = ocean.wave[(backdrop.tick * (2 + i % 4) + i * 23) & WAVE_MASK];
    const int flicker = ocean.wave[(backdrop.tick * (7 + i % 13) + i * 47) & WAVE_MASK];
    const int scintillation = (flicker * (12 + star.y / 4) >> 6) + slow / 5;
    const int light = 35 + (int)(i * 37 % 76) + scintillation;
    const unsigned glow = light > 19 ? light : 19;
    const unsigned amber = i % 7 == 0 ? 14 : 0;
    garden_pixel(star.x, garden_rgb(glow + amber, glow + 8, glow + 22 - amber));
}

static void paint_other_sky(int y)
{
    const unsigned vertical = backdrop.light_y[y];
    for (unsigned x = 0; x < WIDTH / 4; ++x) {
        const unsigned light = (backdrop.light_x[x] * vertical + 32) >> 6;
        const uint32_t color = backdrop.sky[y & 1][light];
        animation_line.pairs[x * 2] = color;
        animation_line.pairs[x * 2 + 1] = color;
    }

    const bool level = animation_scene == MSP2807_LEVEL_WAVE;
    const bool night_sea = animation_scene == MSP2807_OCEAN_STARS;
    if ((level || night_sea) && (y < 8 || y >= 114)) return;
    const unsigned stars = night_sea ? OCEAN_STARS : SKY_STARS;
    for (unsigned i = 0; i < stars; i += level ? 3 : 1) {
        const scene_point star = backdrop.stars[i];
        if (star.y != y || (star.x >= 180 && star.y < 63)) continue;
        if (night_sea) {
            paint_ocean_star(star, i);
            continue;
        }
        const unsigned glow = 85 + garden_wave(backdrop.tick * 3 + i * 23) / 2;
        garden_pixel(star.x, garden_rgb(glow,glow+19,glow+32));
        if (i % 9 == 0) garden_pixel(star.x + 1, garden_rgb(glow / 2,glow / 2 + 9,glow / 2 + 15));
    }
}

static void paint_ocean_moon(int y)
{
    const int dy = y - MOON_Y;
    if (garden_abs(dy) >= MOON_HALO) return;
    const uint16_t silver = garden_rgb(81,92,124);
    for (int pair = (MOON_X - MOON_HALO) / 2; pair < (MOON_X + MOON_HALO) / 2; ++pair) {
        const int dx = pair * 2 + 1 - MOON_X;
        const int halo = MOON_HALO * MOON_HALO - dx * dx - dy * dy;
        if (halo > 0) blend_scene_pair(pair, silver, (halo * halo * 15) >> 21);
    }
    if (garden_abs(dy) > MOON_RADIUS) return;
    for (int dx = -MOON_RADIUS; dx <= MOON_RADIUS; ++dx) {
        const int radius_squared = dx * dx + dy * dy;
        const int coverage = (MOON_RADIUS * MOON_RADIUS + MOON_RADIUS - radius_squared) * 2;
        if (coverage <= 0) continue;
        // Low-contrast markings keep the disc distinct from its diffuse halo.
        const int mare = 24 - (dx + 3) * (dx + 3) - (dy + 1) * (dy + 1);
        const unsigned light = 239 - radius_squared / 7 - (mare > 0 ? mare : 0);
        uint16_t color = garden_rgb(light - 3,light,light + 9);
        const int x = MOON_X + dx;
        if (coverage < 32) {
            const uint8_t *pixel = line_pixels + x * 2;
            color = mix565((pixel[0] << 8) | pixel[1], color, coverage);
        }
        garden_pixel(x, color);
    }
}

static void paint_aurora(int y)
{
    if (y < 4 || y > 116) return;
    const uint16_t green = garden_rgb(50,133,117), violet = garden_rgb(92,79,126);
    for (unsigned x = 0; x < WATER_COLUMNS; ++x) {
        const unsigned a = garden_abs(y - backdrop.aurora[0][x]);
        const unsigned b = garden_abs(y - backdrop.aurora[1][x]);
        if (a < AURORA_RADIUS) {
            blend_scene_pair(x, green, backdrop.aurora_alpha[0][a] * backdrop.aurora_gain[0][x] >> 5);
        }
        if (b < 19) {
            blend_scene_pair(x, violet, backdrop.aurora_alpha[1][b] * backdrop.aurora_gain[1][x] >> 5);
        }
    }
}

static void paint_level_water(int y)
{
    if (y < backdrop.water_top - DISTANT_BLUR) return;
    if (y >= backdrop.water_end) {
        const uint32_t color = backdrop.foreground_water[FOREGROUND_BLUR * 2];
        for (unsigned x = 0; x < WATER_COLUMNS; ++x) animation_line.pairs[x] = color;
        return;
    }
    const uint16_t far = garden_rgb(17,56,63);
    const uint32_t far_pair = packed_pair(far, far);
    for (unsigned x = 0; x < WATER_COLUMNS; ++x) {
        const int edge = y - backdrop.water[0][x];
        if (edge <= -DISTANT_BLUR) continue;
        if (edge < DISTANT_BLUR) {
            blend_scene_pair(x, far, backdrop.water_alpha[edge + DISTANT_BLUR]);
            continue;
        }
        const int near = y - backdrop.water[2][x];
        const int middle = y - backdrop.water[1][x];
        if (near >= FOREGROUND_BLUR) animation_line.pairs[x] = backdrop.foreground_water[FOREGROUND_BLUR * 2];
        else if (near > -FOREGROUND_BLUR) animation_line.pairs[x] = backdrop.foreground_water[near + FOREGROUND_BLUR];
        else if (middle >= MIDDLE_BLUR) animation_line.pairs[x] = backdrop.middle_water[MIDDLE_BLUR * 2];
        else if (middle > -MIDDLE_BLUR) animation_line.pairs[x] = backdrop.middle_water[middle + MIDDLE_BLUR];
        else animation_line.pairs[x] = far_pair;
    }
}

static void paint_ocean_water(int y)
{
    const unsigned depth = y - OCEAN_HORIZON;
    const unsigned swell_step = ocean.row[depth].swell_step;
    const unsigned chop_step = ocean.row[depth].chop_step;
    const unsigned wind_step = ocean.row[depth].wind_step;
    const int ambient = ocean.row[depth].ambient, contrast = ocean.row[depth].contrast;
    const int half_width = ocean.row[depth].reflection_width;
    const int gain = ocean.row[depth].reflection_gain;
    const int falloff = ocean.row[depth].reflection_falloff;
    const uint32_t *palette = ocean.palette[y & 1];
    const unsigned midpoint = WATER_COLUMNS / 2;
    unsigned swell_phase = ocean.row[depth].swell_phase_q8 + ocean.swell_time - midpoint * swell_step;
    unsigned chop_phase = ocean.row[depth].chop_phase_q8 + ocean.chop_time + midpoint * chop_step;
    unsigned wind_phase = ocean.row[depth].wind_phase_q8 + ocean.wind_time - midpoint * wind_step;
    for (int x = 0; x < WATER_COLUMNS; ++x) {
        const int chop = ocean.wave[(chop_phase >> 8) & WAVE_MASK];
        const int wind = ocean.wave[(wind_phase >> 8) & WAVE_MASK];
        const unsigned bent_phase = (swell_phase >> 8) + chop / 8 + wind / 8;
        const int slope = ocean.wave[bent_phase & WAVE_MASK] + (chop + wind) / 4;
        int light = ambient + ((slope * contrast) >> 9);
        const int dx = x - MOON_X / 2;
        if (garden_abs(dx) < half_width) {
            // Keep the light centred under the moon as different crests catch it.
            const int focus = gain - ((dx * dx * falloff) >> 10);
            const int crest = slope - 31;
            light += focus >> 4;
            if (crest > 0) {
                const int glint = focus * (48 + wind / 4) >> 6;
                light += (crest * crest * glint) >> 12;
            }
        }
        animation_line.pairs[x] = palette[light];
        swell_phase += swell_step;
        chop_phase -= chop_step;
        wind_phase += wind_step;
    }
}

static void paint_ocean_headland(int y)
{
    if (y < 100) return;
    const uint16_t rock = garden_rgb(3,6,15);
    for (int x = 0; x < 54; ++x) {
        const int ridge = 106 + x * 4 / 9 - garden_wave(x * 4 + 33) / 24;
        if (y >= ridge) animation_line.pairs[x] = packed_pair(rock, rock);
    }
}

static void paint_polygon(const scene_polygon *shape, int y)
{
    int left = INT32_MAX, right = INT32_MIN;
    for (unsigned i = 0; i < shape->count; ++i) {
        const scene_edge edge = shape->edges[i];
        if (y < edge.y0 || y >= edge.y1) continue;
        const int x = edge.x_q8 + (y - edge.y0) * edge.step_q8;
        if (x < left) left = x;
        if (x > right) right = x;
    }
    if (left < right) paint_span(left, right, shape->color);
}

static void paint_solar_line(int y)
{
    flower_shape sun = backdrop.sun;
    if (garden_abs(y - sun.y) <= sun.y_span) {
        const unsigned warm = 48 + (sun.y - y) / 2;
        sun.color = garden_rgb(171 + warm, 82 + warm, 45 + warm / 3);
        paint_shape(&sun, y);
    }
    paint_polygon(&backdrop.sail, y);
    paint_polygon(&backdrop.foil, y);
    for (unsigned i = 0; i < 4; ++i) {
        const scene_edge edge = backdrop.spars[i];
        if (y >= edge.y0 && y < edge.y1) {
            const int x = edge.x_q8 + (y - edge.y0) * edge.step_q8;
            paint_span(x - 96, x + 216, garden_rgb(94,80,80));
        }
    }
    paint_shape(&backdrop.hub, y);
}

static void paint_other_scene_line(int y)
{
    if (animation_scene == MSP2807_LEVEL_WAVE) {
        if (y < backdrop.sky_end) {
            paint_other_sky(y);
            paint_aurora(y);
        }
        paint_level_water(y);
        return;
    }
    if (animation_scene == MSP2807_OCEAN_STARS && y >= OCEAN_HORIZON) {
        paint_ocean_water(y);
        return;
    }
    paint_other_sky(y);
    if (animation_scene == MSP2807_SOLAR_SAIL) {
        paint_solar_line(y);
        return;
    }
    paint_ocean_headland(y);
    paint_ocean_moon(y);
}
