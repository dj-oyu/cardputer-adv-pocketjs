/* Compiled into msp2807.c only for the USB hardware experiment. */

enum probe_mode { PROBE_FULL, PROBE_SMALL, PROBE_CENTER, PROBE_BANDS };

static esp_err_t probe_window(spi_device_handle_t panel, int left, int top,
                              int width, int height, uint16_t fill, bool trim)
{
    const int right = left + width - 1, bottom = top + height - 1;
    const uint8_t cols[] = {left >> 8, left & 255, right >> 8, right & 255};
    const uint8_t rows[] = {top >> 8, top & 255, bottom >> 8, bottom & 255};
    esp_err_t err = spi_device_acquire_bus(panel, portMAX_DELAY);
    if (err != ESP_OK) return err;
    err = command(panel, 0x2a, cols, sizeof(cols));
    if (err == ESP_OK) err = command(panel, 0x2b, rows, sizeof(rows));
    if (err == ESP_OK) {
        const uint8_t write_pixels = 0x2c;
        gpio_set_level(EXT_CS, 0);
        gpio_set_level(EXT_DC, 0);
        err = send(panel, &write_pixels, 1);
        gpio_set_level(EXT_DC, 1);
        for (int y = top; y <= bottom && err == ESP_OK; ++y) {
            const uint16_t color = trim && y < INSET ? 0xffe0 :
                                   trim && y >= HEIGHT - INSET ? 0x07ff : fill;
            for (int x = 0; x < width; ++x) {
                line_pixels[2 * x] = color >> 8;
                line_pixels[2 * x + 1] = color & 255;
            }
            err = send(panel, line_pixels, width * 2);
        }
        gpio_set_level(EXT_CS, 1);
    }
    spi_device_release_bus(panel);
    return err;
}

static esp_err_t probe_frame(enum probe_mode mode, uint16_t color)
{
    spi_device_handle_t panel = NULL;
    esp_err_t err = add_panel(&panel, PANEL_INIT_HZ);
    if (err != ESP_OK) return err;
    switch (mode) {
    case PROBE_FULL:
        err = probe_window(panel, 0, 0, WIDTH, HEIGHT, color, true);
        break;
    case PROBE_SMALL:
        err = probe_window(panel, 48, 51, 96, 48, color, false);
        break;
    case PROBE_CENTER:
        err = probe_window(panel, 0, INSET, WIDTH, HEIGHT - 2 * INSET, color, false);
        break;
    case PROBE_BANDS:
        for (int y = INSET; y < HEIGHT - INSET && err == ESP_OK; y += 6) {
            err = probe_window(panel, 0, y, WIDTH, 6, color, false);
        }
        break;
    }
    esp_err_t removed = spi_bus_remove_device(panel);
    return err == ESP_OK ? removed : err;
}

/* Keep reads below the ILI9341's 6.67 MHz maximum; writes stay at 10 MHz. */
static bool probe_read_valid, probe_swap_rb;
static unsigned probe_live_remaining, probe_live_errors;

static esp_err_t probe_add_reader(spi_device_handle_t *reader)
{
    const spi_device_interface_config_t config = {
        .mode = 0, .clock_speed_hz = 4000000, .spics_io_num = -1, .queue_size = 1,
    };
    return spi_bus_add_device(SPI3_HOST, &config, reader);
}

static esp_err_t probe_read_register(spi_device_handle_t reader, uint8_t cmd,
                                    uint8_t raw[4])
{
    spi_transaction_t rx = {
        .length = 32, .rxlength = 32,
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
    };
    gpio_set_level(EXT_CS, 0);
    gpio_set_level(EXT_DC, 0);
    esp_err_t err = send(reader, &cmd, 1);
    gpio_set_level(EXT_DC, 1);
    if (err == ESP_OK) err = spi_device_polling_transmit(reader, &rx);
    gpio_set_level(EXT_CS, 1);
    if (err == ESP_OK) memcpy(raw, rx.rx_data, 4);
    return err;
}

static uint16_t swap_rb(uint16_t color)
{
    return (color << 11) | ((color >> 11) & 31) | (color & 0x07e0);
}

static esp_err_t probe_read_pixel(spi_device_handle_t reader, int x, int y,
                                 uint16_t *color)
{
    const uint8_t cols[] = {x >> 8, x & 255, x >> 8, x & 255};
    const uint8_t rows[] = {y >> 8, y & 255, y >> 8, y & 255};
    uint8_t raw[4] = {0};
    esp_err_t err = spi_device_acquire_bus(reader, portMAX_DELAY);
    if (err != ESP_OK) return err;
    err = command(reader, 0x2a, cols, sizeof(cols));
    if (err == ESP_OK) err = command(reader, 0x2b, rows, sizeof(rows));
    if (err == ESP_OK) err = probe_read_register(reader, 0x2e, raw);
    spi_device_release_bus(reader);
    if (err == ESP_OK) {
        /* RAMRD: one dummy byte, then three color channels. */
        *color = ((raw[1] & 0xf8) << 8) | ((raw[2] & 0xfc) << 3) | (raw[3] >> 3);
    }
    return err;
}

static void probe_status(spi_device_handle_t reader)
{
    const uint8_t regs[] = {0x0a, 0x0b, 0x0c, 0xd3};
    if (spi_device_acquire_bus(reader, portMAX_DELAY) != ESP_OK) return;
    for (size_t i = 0; i < sizeof(regs); ++i) {
        uint8_t raw[4] = {0};
        esp_err_t err = probe_read_register(reader, regs[i], raw);
        ESP_LOGI(TAG, "MSP_PROBE_REG cmd=%02x raw=%02x:%02x:%02x:%02x err=%s",
                 regs[i], raw[0], raw[1], raw[2], raw[3], esp_err_to_name(err));
    }
    spi_device_release_bus(reader);
}

static void probe_calibrate(spi_device_handle_t reader)
{
    uint16_t a = 0, b = 0, c = 0;
    bool read_ok = probe_read_pixel(reader, 16, 12, &a) == ESP_OK &&
                   probe_read_pixel(reader, 16, 227, &b) == ESP_OK &&
                   probe_read_pixel(reader, 160, 120, &c) == ESP_OK;
    bool rgb = a == 0xffe0 && b == 0x07ff && c == 0x0010;
    bool bgr = swap_rb(a) == 0xffe0 && swap_rb(b) == 0x07ff && swap_rb(c) == 0x0010;
    probe_read_valid = read_ok && (rgb || bgr);
    probe_swap_rb = bgr;
    ESP_LOGI(TAG, "MSP_PROBE_GRAM valid=%u swap_rb=%u known=%04x/%04x/%04x",
             probe_read_valid, probe_swap_rb, a, b, c);
}

typedef struct { int x, y; uint16_t expected; } probe_pixel;

static unsigned probe_compare(spi_device_handle_t reader, const probe_pixel *points,
                              unsigned count, bool report)
{
    unsigned mismatches = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint16_t actual = 0;
        esp_err_t err = probe_read_pixel(reader, points[i].x, points[i].y, &actual);
        if (probe_swap_rb) actual = swap_rb(actual);
        if (err != ESP_OK || actual != points[i].expected) {
            ++mismatches;
            if (report) {
                ESP_LOGW(TAG, "MSP_PROBE_MISMATCH x=%d y=%d expected=%04x actual=%04x err=%s",
                         points[i].x, points[i].y, points[i].expected, actual,
                         esp_err_to_name(err));
            }
        }
    }
    return mismatches;
}

static void probe_check_live(void)
{
    if (!probe_read_valid || !probe_live_remaining) return;
    const unsigned left = --probe_live_remaining;
    if (left % 8 != 0) return;
    const int xs[] = {12, 160, 307};
    const int ys[] = {31, 120, 208};
    probe_pixel points[5] = {{10, 0, 0x1105}, {10, 239, 0x1105}};
    for (unsigned i = 0; i < 3; ++i) {
        int x = xs[i], y = ys[i];
        const int source_y = (y - INSET) * 3 / (4 * sample_step);
        points[i + 2] = (probe_pixel) {
            x, y, snapshot[source_y * sample_width + x * 3 / (4 * sample_step)]
        };
    }
    spi_device_handle_t reader = NULL;
    if (probe_add_reader(&reader) == ESP_OK) {
        probe_live_errors += probe_compare(reader, points, 5, probe_live_errors < 3);
        spi_bus_remove_device(reader);
    } else probe_live_errors += 5;
    if (left == 0) {
        ESP_LOGI(TAG, "MSP_PROBE_LIVE_RESULT partial=%u frames=32 checks=20 bad=%u",
                 probe_live_partial, probe_live_errors);
    }
}

void msp2807_probe_run(void)
{
    static const struct {
        const char *name;
        enum probe_mode mode;
        unsigned interval_ms, frames, pixels;
        bool read_each;
    } tests[] = {
        {"A_FULL_4", PROBE_FULL, 250, 16, 320*240, true},
        {"B_RECT_4", PROBE_SMALL, 250, 16, 96*48, true},
        {"C_CENTER_4", PROBE_CENTER, 250, 16, 320*180, true},
        {"D_CENTER_6", PROBE_CENTER, 167, 24, 320*180, true},
        {"E_BANDS_6", PROBE_BANDS, 167, 24, 320*180, true},
        {"F_BANDS_8", PROBE_BANDS, 125, 32, 320*180, true},
        {"G_CENTER_4_BURST", PROBE_CENTER, 250, 48, 320*180, false},
        {"H_BANDS_6_BURST", PROBE_BANDS, 167, 48, 320*180, false},
        {"I_FULL_4", PROBE_FULL, 250, 16, 320*240, true},
    };

    if (!writer) {
        ESP_LOGE(TAG, "MSP_PROBE_DONE ready=0");
        return;
    }
    msp2807_home_pause();
    esp_err_t err = configure_pins();
    if (err == ESP_OK) err = gpio_set_level(EXT_BL, 1);
    if (err == ESP_OK) {
        spi_device_handle_t panel = NULL;
        err = add_panel(&panel, PANEL_INIT_HZ);
        if (err == ESP_OK) {
            err = spi_device_acquire_bus(panel, portMAX_DELAY);
            if (err == ESP_OK) {
                err = init_panel(panel);
                spi_device_release_bus(panel);
            }
            esp_err_t removed = spi_bus_remove_device(panel);
            if (err == ESP_OK) err = removed;
        }
    }
    ESP_LOGI(TAG, "MSP_PROBE_START clock=10000000 transport=polling");
    unsigned finished = 0;
    spi_device_handle_t reader = NULL;
    probe_read_valid = false;
    if (err == ESP_OK && probe_add_reader(&reader) == ESP_OK) {
        probe_status(reader);
        err = probe_frame(PROBE_FULL, 0x0010);
        if (err == ESP_OK) probe_calibrate(reader);
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]) && err == ESP_OK; ++i) {
        /* Reset the two sentinel bars once, then leave them outside the window. */
        err = probe_frame(PROBE_FULL, 0x0010);
        if (err != ESP_OK) break;
        ESP_LOGI(TAG, "MSP_PROBE_PHASE %s frames=%u interval=%u bytes=%u",
                 tests[i].name, tests[i].frames, tests[i].interval_ms, 2 * tests[i].pixels);
        const int64_t phase_start = esp_timer_get_time();
        uint64_t spent = 0;
        unsigned max_us = 0, low = 0, late = 0, count = 0, checked = 0, bad = 0;
        for (unsigned n = 0; n < tests[i].frames; ++n) {
            int64_t frame_start = esp_timer_get_time();
            uint16_t color = ((n * tests[i].interval_ms / 500) & 1) ? 0xf81f : 0x07e0;
            err = probe_frame(tests[i].mode, color);
            unsigned took = (unsigned)(esp_timer_get_time() - frame_start);
            if (err != ESP_OK) break;
            ++count;
            low += !gpio_get_level(EXT_BL);
            spent += took;
            if (took > max_us) max_us = took;
            if (reader && probe_read_valid && (tests[i].read_each || n + 1 == tests[i].frames)) {
                const bool small = tests[i].mode == PROBE_SMALL;
                const uint16_t outside = small ? 0x0010 : color;
                const probe_pixel points[] = {
                    {16, 12, 0xffe0}, {16, 227, 0x07ff},
                    {48, 51, color}, {143, 98, color}, {47, 51, outside},
                    {144, 98, outside}, {0, 30, outside}, {319, 209, outside},
                };
                bad += probe_compare(reader, points, 8, bad < 3);
                checked += 8;
            }
            int64_t remaining = phase_start + (int64_t)(n + 1) * tests[i].interval_ms * 1000
                              - esp_timer_get_time();
            if (remaining >= 1000) vTaskDelay(pdMS_TO_TICKS((remaining + 999) / 1000));
            else if (remaining < 0) ++late;
        }
        const unsigned elapsed = (unsigned)(esp_timer_get_time() - phase_start);
        ESP_LOGI(TAG, "MSP_PROBE_RESULT %s done=%u mean_us=%u max_us=%u elapsed_us=%u late=%u bl_low=%u checked=%u bad=%u err=%s",
                 tests[i].name, count, count ? (unsigned)(spent / count) : 0, max_us,
                 elapsed, late, low, checked, bad, esp_err_to_name(err));
        if (err == ESP_OK) ++finished;
    }
    if (reader) spi_bus_remove_device(reader);
    ESP_LOGI(TAG, "MSP_PROBE_DONE phases=%u err=%s", finished, esp_err_to_name(err));
}

void msp2807_probe_live(bool partial)
{
    msp2807_home_pause();
    probe_live_partial = partial;
    probe_live_errors = 0;
    probe_live_remaining = probe_read_valid ? 32 : 0;
    ESP_LOGI(TAG, "MSP_PROBE_LIVE partial=%u", (unsigned)partial);
}
