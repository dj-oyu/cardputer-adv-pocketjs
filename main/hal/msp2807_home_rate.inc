enum {
    RATE_WARMUP_US = 1200000,
#ifdef MSP2807_HOME_ANIMATION
    RATE_SHORT_US = 6000000, RATE_SOAK_US = 18000000, RATE_SCENE_US = 8000000,
#else
    RATE_SHORT_US = 9000000, RATE_SOAK_US = 60000000,
#endif
    RATE_READ_HZ = 4000000, RATE_ROW_BYTES = (1 + WIDTH * 3 + 3) & ~3,
};
#ifdef MSP2807_HOME_ANIMATION
static const unsigned rate_intervals[] = {UPDATE_US, UPDATE_US};
#else
static const unsigned rate_intervals[] = {250000, 166667, 125000, 100000, 83333, 66667, 50000, 0};
#endif
enum { RATE_PHASES = sizeof(rate_intervals) / sizeof(rate_intervals[0]) };

typedef struct {
    int64_t first, last;
    unsigned frames, max_gap, write_errors, read_errors, bl_low;
    unsigned bin, bin_frames, min_bin, max_bin;
    unsigned checked, bad, full_checked, full_bad;
    unsigned slots, timer_skips, writer_skips;
    uint64_t write_total;
} rate_stats;

static atomic_bool rate_requested;
#ifdef MSP2807_HOME_ANIMATION
static atomic_bool scene_check_requested;
static bool checking_scene;

void msp2807_home_scene_check(void)
{
    atomic_store(&scene_check_requested, true);
}
#endif
static bool rate_running, rate_soak;
static unsigned rate_phase, rate_candidates[RATE_PHASES];
static int64_t rate_warm_until;
static rate_stats rate;
static spi_device_handle_t rate_reader;
static DMA_ATTR uint8_t rate_raw[RATE_ROW_BYTES];
static DMA_ATTR uint8_t rate_zero[RATE_ROW_BYTES];

void msp2807_home_rate_start(void)
{
    atomic_store(&rate_requested, true);
}

static void select_rate(unsigned phase, bool soak, int64_t now)
{
    rate = (rate_stats){0};
    rate_phase = phase;
    rate_soak = soak;
    rate_warm_until = now + RATE_WARMUP_US;
    unsigned duration = soak ? RATE_SOAK_US : RATE_SHORT_US;
#ifdef MSP2807_HOME_ANIMATION
    measure_clock = phase != 0;
    if (checking_scene) duration = RATE_SCENE_US;
    ESP_LOGI(TAG, "RATE_CLOCK phase=%u overlay=%u valid=%u", phase, measure_clock, home_clock.valid);
#endif
    atomic_store(&home_interval_us, rate_intervals[phase]);
    ESP_LOGI(TAG, "RATE_BEGIN phase=%u soak=%u interval_us=%u duration_s=%u",
             phase, soak, rate_intervals[phase], duration / 1000000);
}

static void finish_rate(bool pass, unsigned fps_milli)
{
    if (rate_reader) spi_bus_remove_device(rate_reader);
    rate_reader = NULL;
    rate_running = false;
    atomic_store(&home_interval_us, UPDATE_US);
#ifdef MSP2807_HOME_ANIMATION
    measure_clock = true;
#endif
    ESP_LOGI(TAG, "RATE_DONE pass=%u phase=%u interval_us=%u fps_milli=%u",
             pass, rate_phase, rate_intervals[rate_phase], fps_milli);
}

static esp_err_t rate_read_row(unsigned y)
{
    const uint8_t cols[] = {0, 0, (WIDTH - 1) >> 8, (WIDTH - 1) & 255};
    const uint8_t rows[] = {0, y, 0, y};
    esp_err_t err = spi_device_acquire_bus(rate_reader, portMAX_DELAY);
    if (err != ESP_OK) return err;
    err = command(rate_reader, 0x2a, cols, sizeof(cols));
    if (err == ESP_OK) err = command(rate_reader, 0x2b, rows, sizeof(rows));
    if (err == ESP_OK) {
        const uint8_t cmd = 0x2e;
        gpio_set_level(EXT_CS, 0);
        gpio_set_level(EXT_DC, 0);
        err = send(rate_reader, &cmd, 1);
        gpio_set_level(EXT_DC, 1);
        if (err == ESP_OK) {
            spi_transaction_t txn = {
                .length = RATE_ROW_BYTES * 8, .rxlength = RATE_ROW_BYTES * 8,
                .tx_buffer = rate_zero, .rx_buffer = rate_raw,
            };
            err = spi_device_polling_transmit(rate_reader, &txn);
        }
        gpio_set_level(EXT_CS, 1);
    }
    spi_device_release_bus(rate_reader);
    return err;
}

static uint16_t rate_read_color(unsigned x)
{
    const uint8_t *p = rate_raw + 1 + 3 * x;
    return ((p[0] & 0xf8) << 8) | ((p[1] & 0xfc) << 3) | (p[2] >> 3);
}

static void rate_compare_row(unsigned y, unsigned *checked, unsigned *bad)
{
    esp_err_t err = rate_read_row(y);
    if (err != ESP_OK) {
        ++rate.read_errors;
        if (rate.read_errors <= 3) {
            ESP_LOGW(TAG, "RATE_READ_ERROR row=%u err=%s", y, esp_err_to_name(err));
        }
        return;
    }
    make_line(y);
    for (unsigned x = 0; x < WIDTH; ++x) {
        const uint16_t got = rate_read_color(x);
        const uint16_t want = (line_pixels[2 * x] << 8) | line_pixels[2 * x + 1];
        if (got != want && ++*bad <= 3) {
            ESP_LOGW(TAG, "RATE_MISMATCH phase=%u frame=%u x=%u y=%u want=%04x got=%04x",
                     rate_phase, rate.frames, x, y, want, got);
        }
    }
    *checked += WIDTH;
}

#ifdef MSP2807_HOME_ANIMATION
static void log_animation_row(unsigned y)
{
    enum { BLOCK = 40 };
    static const char hex[] = "0123456789abcdef";
    for (unsigned x = 0; x < WIDTH; x += BLOCK) {
        char line[4 * BLOCK + 1];
        for (unsigned col = 0; col < BLOCK; ++col) {
            const uint16_t color = rate_read_color(x + col);
            line[4 * col] = hex[color >> 12];
            line[4 * col + 1] = hex[(color >> 8) & 15];
            line[4 * col + 2] = hex[(color >> 4) & 15];
            line[4 * col + 3] = hex[color & 15];
        }
        line[sizeof(line) - 1] = 0;
        ESP_LOGI(TAG, "ANIM_PIX y=%u x=%u data=%s", y, x, line);
        vTaskDelay(pdMS_TO_TICKS(3));
    }
}
#endif

static void record_rate_frame(int64_t now, unsigned write_us)
{
    if (!rate.frames) {
        rate.first = now;
        rate.min_bin = UINT32_MAX;
        rate.slots = atomic_load(&home_slots);
        rate.timer_skips = atomic_load(&home_timer_skips);
        rate.writer_skips = atomic_load(&home_writer_skips);
    } else {
        const unsigned gap = (unsigned)(now - rate.last);
        if (gap > rate.max_gap) rate.max_gap = gap;
    }
    const unsigned bin = (now - rate.first) / 1000000;
    if (bin != rate.bin) {
        if (rate.bin_frames < rate.min_bin) rate.min_bin = rate.bin_frames;
        if (rate.bin_frames > rate.max_bin) rate.max_bin = rate.bin_frames;
        if (bin - rate.bin > 1) rate.min_bin = 0;
        rate.bin = bin;
        rate.bin_frames = 0;
    }
    ++rate.bin_frames;
    ++rate.frames;
    rate.last = now;
    rate.write_total += write_us;
    rate.bl_low += !gpio_get_level(EXT_BL);
}

static void advance_rate(int64_t elapsed)
{
    const unsigned slots = atomic_load(&home_slots) - rate.slots + 1;
    const unsigned timer_skips = atomic_load(&home_timer_skips) - rate.timer_skips;
    const unsigned writer_skips = atomic_load(&home_writer_skips) - rate.writer_skips;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        rate_compare_row(y, &rate.full_checked, &rate.full_bad);
#ifdef MSP2807_HOME_ANIMATION
        if (rate_soak && !rate.read_errors) log_animation_row(y);
#endif
        if ((y & 31) == 31) vTaskDelay(1);
    }
    const unsigned fps_milli = (rate.frames - 1) * 1000000000ULL / elapsed;
    const bool valid = !rate.bad && !rate.full_bad && !rate.read_errors && !rate.write_errors &&
                       !rate.bl_low && rate.full_checked == WIDTH * HEIGHT && rate.checked;
    ESP_LOGI(TAG, "RATE_RESULT phase=%u soak=%u interval_us=%u frames=%u elapsed_us=%u fps_milli=%u min_1s=%u max_1s=%u max_gap_us=%u avg_write_us=%u home_slots=%u timer_skips=%u writer_skips=%u samples=%u bad=%u full=%u full_bad=%u read_errors=%u write_errors=%u bl_low=%u pass=%u",
             rate_phase, rate_soak, rate_intervals[rate_phase], rate.frames, (unsigned)elapsed,
             fps_milli, rate.min_bin, rate.max_bin, rate.max_gap, (unsigned)(rate.write_total / rate.frames),
             slots, timer_skips, writer_skips, rate.checked, rate.bad, rate.full_checked, rate.full_bad,
             rate.read_errors, rate.write_errors, rate.bl_low, valid);

    bool done = rate_soak && valid;
#ifdef MSP2807_HOME_ANIMATION
    done |= checking_scene;
#endif
    if (done) {
        finish_rate(valid, fps_milli);
        return;
    }
    rate_candidates[rate_phase] = !rate_soak && valid ? fps_milli : 0;
    if (!rate_soak && rate_phase + 1 < RATE_PHASES) {
        select_rate(rate_phase + 1, false, esp_timer_get_time());
        return;
    }
#ifdef MSP2807_HOME_ANIMATION
    if (rate_candidates[1]) {
        select_rate(1, true, esp_timer_get_time());
        return;
    }
#endif
    unsigned best = 0, candidate = 0;
    for (unsigned i = 0; i < RATE_PHASES; ++i) {
        if (rate_candidates[i] && (!best || rate_candidates[i] > best + 150)) {
            best = rate_candidates[i];
            candidate = i;
        }
    }
    if (best) select_rate(candidate, true, esp_timer_get_time());
    else finish_rate(false, 0);
}

static void measure_home_rate(int64_t completed, unsigned write_us, esp_err_t err)
{
    const bool sweep_requested = atomic_exchange(&rate_requested, false);
#ifdef MSP2807_HOME_ANIMATION
    const bool check_requested = atomic_exchange(&scene_check_requested, false);
#else
    const bool check_requested = false;
#endif
    if ((sweep_requested || check_requested) && !rate_running) {
        int khz = 0;
        if (add_panel(&rate_reader, RATE_READ_HZ) != ESP_OK ||
            spi_device_get_actual_freq(rate_reader, &khz) != ESP_OK || khz != RATE_READ_HZ / 1000) {
            ESP_LOGW(TAG, "RATE_READ_CLOCK khz=%d", khz);
            finish_rate(false, 0);
            return;
        }
        memset(rate_candidates, 0, sizeof(rate_candidates));
        rate_running = true;
        ESP_LOGI(TAG, "RATE_START write_khz=%d read_khz=%d", HOME_WRITE_HZ / 1000, khz);
#ifdef MSP2807_HOME_ANIMATION
        checking_scene = check_requested;
        if (checking_scene) ESP_LOGI(TAG, "RATE_SCENE scene=%u", animation_scene);
#endif
        select_rate(check_requested ? 1 : 0, check_requested, completed);
    }
    if (!rate_running || completed < rate_warm_until) return;
    if (err != ESP_OK) {
        ++rate.write_errors;
        return;
    }

    record_rate_frame(completed, write_us);
    if (rate.frames % 8 == 1) {
        const unsigned y = (rate.frames / 8 * 37) % (HEIGHT - 2 * INSET);
        rate_compare_row(y + INSET, &rate.checked, &rate.bad);
        rate_compare_row((y + 83) % (HEIGHT - 2 * INSET) + INSET, &rate.checked, &rate.bad);
        rate_compare_row(rate.frames / 8 % 2 ? HEIGHT - 1 : 0, &rate.checked, &rate.bad);
    }
    const int64_t elapsed = completed - rate.first;
#ifdef MSP2807_HOME_ANIMATION
    if (checking_scene) {
        if (elapsed >= RATE_SCENE_US) advance_rate(elapsed);
        return;
    }
#endif
    if (elapsed >= (rate_soak ? RATE_SOAK_US : RATE_SHORT_US)) advance_rate(elapsed);
}
