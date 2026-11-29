/* Full-GRAM SPI clock sweep, entered only through the USB lab command. */
enum { SWEEP_ROW_BYTES = (1 + WIDTH * 3 + 3) & ~3 };

typedef struct {
    unsigned pixels, bad, frames, write_us;
    int actual_khz;
    esp_err_t err;
} sweep_result;

static esp_err_t sweep_add_writer(int speed_hz, spi_device_handle_t *writer_port)
{
    const spi_device_interface_config_t config = {
        .mode = 0, .clock_speed_hz = speed_hz, .spics_io_num = -1, .queue_size = 1,
        .flags = SPI_DEVICE_NO_DUMMY,  // This handle sends only; the reader is separate.
    };
    return spi_bus_add_device(SPI3_HOST, &config, writer_port);
}

static esp_err_t sweep_reset_panel(void)
{
    spi_device_handle_t port = NULL;
    esp_err_t err = sweep_add_writer(10000000, &port);
    if (err != ESP_OK) return err;
    err = spi_device_acquire_bus(port, portMAX_DELAY);
    if (err == ESP_OK) {
        err = init_panel(port);
        spi_device_release_bus(port);
    }
    esp_err_t removed = spi_bus_remove_device(port);
    return err == ESP_OK ? removed : err;
}

static uint16_t sweep_pattern(unsigned x, unsigned y, unsigned seed)
{
    /* Mix reproducible random pixels with highly alternating RGB565 rows. */
    if ((y & 7) == 0) return (x ^ seed) & 1 ? 0xaaaa : 0x5555;
    if ((y & 7) == 1) return (x ^ seed) & 1 ? 0x0000 : 0xffff;
    uint32_t v = x * 0x9e3779b9u + y * 0x85ebca6bu + seed * 0xc2b2ae35u;
    v = (v ^ (v >> 16)) * 0x7feb352du;
    return (uint16_t)(v ^ (v >> 15));
}

static esp_err_t sweep_window(spi_device_handle_t port, int top, int bottom)
{
    const uint8_t cols[] = {0, 0, (WIDTH - 1) >> 8, (WIDTH - 1) & 255};
    const uint8_t rows[] = {0, top, 0, bottom};
    esp_err_t err = command(port, 0x2a, cols, sizeof(cols));
    if (err == ESP_OK) err = command(port, 0x2b, rows, sizeof(rows));
    return err;
}

static esp_err_t sweep_write(spi_device_handle_t port, unsigned seed, bool partial)
{
    const int top = partial ? INSET : 0;
    const int end = partial ? HEIGHT - INSET : HEIGHT;
    esp_err_t err = spi_device_acquire_bus(port, portMAX_DELAY);
    if (err != ESP_OK) return err;
    err = sweep_window(port, top, end - 1);
    if (err == ESP_OK) {
        const uint8_t cmd = 0x2c;
        gpio_set_level(EXT_CS, 0);
        gpio_set_level(EXT_DC, 0);
        err = send(port, &cmd, 1);
        gpio_set_level(EXT_DC, 1);
        for (int y = top; y < end && err == ESP_OK; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                uint16_t color = sweep_pattern(x, y, seed);
                line_pixels[2 * x] = color >> 8;
                line_pixels[2 * x + 1] = color & 255;
            }
            err = send(port, line_pixels, sizeof(line_pixels));
        }
        gpio_set_level(EXT_CS, 1);
    }
    spi_device_release_bus(port);
    return err;
}

static esp_err_t sweep_read_row(spi_device_handle_t reader, int y,
                                const uint8_t *zero, uint8_t *raw)
{
    esp_err_t err = spi_device_acquire_bus(reader, portMAX_DELAY);
    if (err != ESP_OK) return err;
    err = sweep_window(reader, y, y);
    if (err == ESP_OK) {
        const uint8_t cmd = 0x2e;
        gpio_set_level(EXT_CS, 0);
        gpio_set_level(EXT_DC, 0);
        err = send(reader, &cmd, 1);
        gpio_set_level(EXT_DC, 1);
        if (err == ESP_OK) {
            spi_transaction_t txn = {
                .length = SWEEP_ROW_BYTES * 8, .rxlength = SWEEP_ROW_BYTES * 8,
                .tx_buffer = zero, .rx_buffer = raw,
            };
            err = spi_device_polling_transmit(reader, &txn);
        }
        gpio_set_level(EXT_CS, 1);
    }
    spi_device_release_bus(reader);
    return err;
}

static sweep_result sweep_case(const char *phase, int speed_hz, unsigned frames,
                               spi_device_handle_t reader, const uint8_t *zero,
                               uint8_t *raw)
{
    sweep_result result = {0};
    spi_device_handle_t port = NULL;
    result.err = sweep_reset_panel();
    if (result.err == ESP_OK) result.err = sweep_add_writer(speed_hz, &port);
    if (result.err == ESP_OK) result.err = spi_device_get_actual_freq(port, &result.actual_khz);
    ESP_LOGI(TAG, "MSP_CLOCK_BEGIN phase=%s requested_hz=%d actual_khz=%d trials=%u",
             phase, speed_hz, result.actual_khz, frames);
    unsigned base_seed = 0;
    for (unsigned n = 0; n < frames && result.err == ESP_OK; ++n) {
        const unsigned seed = (unsigned)speed_hz ^ (n + 1);
        const bool partial = n & 1;
        if (!partial) base_seed = seed;
        int64_t began = esp_timer_get_time();
        result.err = sweep_write(port, seed, partial);
        result.write_us += (unsigned)(esp_timer_get_time() - began);
        if (result.err != ESP_OK) break;
        for (int y = 0; y < HEIGHT && result.err == ESP_OK; ++y) {
            result.err = sweep_read_row(reader, y, zero, raw);
            if (result.err != ESP_OK) break;
            const unsigned row_seed = partial && y >= INSET && y < HEIGHT-INSET ? seed : base_seed;
            for (int x = 0; x < WIDTH; ++x) {
                const uint8_t *p = raw + 1 + 3*x;
                uint16_t got = ((p[0] & 0xf8) << 8) | ((p[1] & 0xfc) << 3) | (p[2] >> 3);
                if (probe_swap_rb) got = swap_rb(got);
                const uint16_t want = sweep_pattern(x, y, row_seed);
                ++result.pixels;
                if (got == want) continue;
                if (++result.bad <= 3) {
                    ESP_LOGW(TAG, "MSP_CLOCK_MISMATCH actual_khz=%d frame=%u x=%d y=%d want=%04x got=%04x",
                             result.actual_khz, n, x, y, want, got);
                }
            }
            if ((y & 31) == 31) vTaskDelay(1);
        }
        if (result.err == ESP_OK) ++result.frames;
    }
    if (port) {
        esp_err_t removed = spi_bus_remove_device(port);
        if (result.err == ESP_OK) result.err = removed;
    }
    ESP_LOGI(TAG, "MSP_CLOCK_RESULT phase=%s requested_hz=%d actual_khz=%d frames=%u pixels=%u bad=%u avg_write_us=%u err=%s",
             phase, speed_hz, result.actual_khz, result.frames, result.pixels, result.bad,
             result.frames ? result.write_us / result.frames : 0, esp_err_to_name(result.err));
    return result;
}

static bool sweep_pass(sweep_result r, unsigned frames)
{
    return r.err == ESP_OK && !r.bad && r.frames == frames && r.pixels == frames * WIDTH * HEIGHT;
}

void msp2807_probe_clock(void)
{
    static const int speeds[] = {10000000, 11428572, 13333334, 16000000,
                                 20000000, 26666667, 40000000, 80000000};
    sweep_result scans[sizeof(speeds) / sizeof(speeds[0])] = {0};
    const unsigned caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    spi_device_handle_t reader = NULL;
    uint8_t *raw = heap_caps_malloc(SWEEP_ROW_BYTES, caps);
    uint8_t *zero = heap_caps_calloc(SWEEP_ROW_BYTES, 1, caps);
    int read_khz = 0, best_khz = 0;
    bool control_ok = false;

    msp2807_home_pause();
    probe_live_partial = false;
    probe_live_remaining = 0;
    if (!writer || !raw || !zero || configure_pins() != ESP_OK ||
        probe_add_reader(&reader) != ESP_OK ||
        spi_device_get_actual_freq(reader, &read_khz) != ESP_OK || read_khz != 4000) {
        goto finish;
    }
    gpio_set_level(EXT_BL, 1);
    ESP_LOGI(TAG, "MSP_CLOCK_START read_khz=%d full_pixels=%d", read_khz, WIDTH*HEIGHT);
    if (sweep_reset_panel() != ESP_OK || probe_frame(PROBE_FULL, 0x0010) != ESP_OK) goto finish;
    probe_calibrate(reader);
    if (!probe_read_valid) goto finish;

    for (size_t i = 0; i < sizeof(speeds) / sizeof(speeds[0]); ++i) {
        scans[i] = sweep_case("scan", speeds[i], 4, reader, zero, raw);
        if (i == 0 && !sweep_pass(scans[i], 4)) goto finish;
    }
    for (int i = (int)(sizeof(speeds) / sizeof(speeds[0])) - 1; i >= 0; --i) {
        if (!sweep_pass(scans[i], 4)) continue;
        sweep_result long_run = sweep_case("repeat", speeds[i], 24, reader, zero, raw);
        if (sweep_pass(long_run, 24)) {
            best_khz = long_run.actual_khz;
            break;
        }
    }
    for (size_t i = 0; i < sizeof(speeds) / sizeof(speeds[0]); ++i) {
        if (scans[i].actual_khz > best_khz && !sweep_pass(scans[i], 4)) {
            (void)sweep_case("above", speeds[i], 4, reader, zero, raw);
            break;
        }
    }
    control_ok = sweep_pass(sweep_case("control", 10000000, 4, reader, zero, raw), 4);
finish:
    if (reader) spi_bus_remove_device(reader);
    heap_caps_free(raw);
    heap_caps_free(zero);
    if (writer) sweep_reset_panel();
    ESP_LOGI(TAG, "MSP_CLOCK_DONE read_khz=%d best_khz=%d control_ok=%u",
             read_khz, best_khz, control_ok);
}
