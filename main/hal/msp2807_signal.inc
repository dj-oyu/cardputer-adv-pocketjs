/* Test bus settings without changing the wiring or the 4 MHz read path. */
enum { SIGNAL_SCK = 40, SIGNAL_MOSI = 14, SIGNAL_ROWS = 32, SIGNAL_SOAK_FRAMES = 240 };
static unsigned soak_remaining, soak_pixels, soak_bad;

static uint16_t signal_color(const uint8_t *p)
{
    uint16_t color = ((p[0] & 0xf8) << 8) | ((p[1] & 0xfc) << 3) | (p[2] >> 3);
    return probe_swap_rb ? swap_rb(color) : color;
}

static uint16_t signal_pattern(unsigned x, unsigned y)
{
    /* Keep each row's colors unique and distinguish them from untouched GRAM. */
    return 0x8000 | ((x * 613 + y * 193) & 0x7fff);
}

static esp_err_t signal_write(spi_device_handle_t port, unsigned chunk, int pixel_hz)
{
    esp_err_t err = spi_device_acquire_bus(port, portMAX_DELAY);
    if (err != ESP_OK) return err;

    for (int y = INSET; y < INSET + SIGNAL_ROWS && err == ESP_OK; ++y) {
        const uint8_t cols[] = {0, 0, (WIDTH - 1) >> 8, (WIDTH - 1) & 255};
        const uint8_t rows[] = {0, y, 0, y};
        err = split_command(port, HOME_WRITE_HZ, 0x2a, cols, sizeof(cols));
        if (err == ESP_OK) err = split_command(port, HOME_WRITE_HZ, 0x2b, rows, sizeof(rows));
        if (err != ESP_OK) break;
        const uint8_t cmd = 0x2c;
        gpio_set_level(EXT_CS, 0);
        gpio_set_level(EXT_DC, 0);
        err = split_tx(port, HOME_WRITE_HZ, &cmd, 1);
        gpio_set_level(EXT_DC, 1);
        for (unsigned x = 0; x < WIDTH; ++x) {
            uint16_t color = signal_pattern(x, y);
            line_pixels[2 * x] = color >> 8;
            line_pixels[2 * x + 1] = color;
        }
        for (unsigned x = 0; x < WIDTH && err == ESP_OK; x += chunk) {
            err = split_tx(port, pixel_hz, line_pixels + 2 * x, 2 * chunk);
        }
        gpio_set_level(EXT_CS, 1);
    }
    spi_device_release_bus(port);
    return err;
}

static bool signal_case(spi_device_handle_t port, spi_device_handle_t reader,
                        int pixel_hz, unsigned chunk, gpio_drive_cap_t sck, gpio_drive_cap_t mosi,
                        gpio_drive_cap_t base_sck, gpio_drive_cap_t base_mosi,
                        const uint8_t *zero, uint8_t *raw, bool dump)
{
    /* Restore the baseline drive before each read and for the next sentinel fill. */
    esp_err_t err = probe_frame(PROBE_CENTER, 0x0010);
    if (err == ESP_OK) err = gpio_set_drive_capability(SIGNAL_SCK, sck);
    if (err == ESP_OK) err = gpio_set_drive_capability(SIGNAL_MOSI, mosi);
    const int64_t began = esp_timer_get_time();
    if (err == ESP_OK) err = signal_write(port, chunk, pixel_hz);
    const unsigned write_us = (unsigned)(esp_timer_get_time() - began);
    int actual_khz = 0;
    if (err == ESP_OK) err = spi_device_get_actual_freq(port, &actual_khz);
    gpio_set_drive_capability(SIGNAL_SCK, base_sck);
    gpio_set_drive_capability(SIGNAL_MOSI, base_mosi);

    unsigned bad = 0, untouched = 0, from_same_row = 0, first_bad = WIDTH, checked = 0;
    for (int y = INSET; y < INSET + SIGNAL_ROWS && err == ESP_OK; ++y) {
        err = sweep_read_row(reader, y, zero, raw);
        if (err != ESP_OK) break;
        for (unsigned x = 0; x < WIDTH; ++x) {
            uint16_t got = signal_color(raw + 1 + 3 * x);
            ++checked;
            if (got == signal_pattern(x, y)) continue;
            ++bad;
            if (x < first_bad) first_bad = x;
            untouched += got == 0x0010;
            /* 24429 is the modular inverse of 613 modulo 32768. */
            unsigned source_x = (((unsigned)got - y * 193u) * 24429u) & 0x7fffu;
            from_same_row += (got & 0x8000) && source_x < WIDTH;
        }
        if (dump && y < INSET + 3) {
            for (unsigned x = 0; x < WIDTH; x += 32) {
                static const char hex[] = "0123456789abcdef";
                char row[32 * 4 + 1];
                for (unsigned j = 0; j < 32; ++j) {
                    const uint16_t got = signal_color(raw + 1 + 3 * (x + j));
                    row[4 * j] = hex[got >> 12];
                    row[4 * j + 1] = hex[(got >> 8) & 15];
                    row[4 * j + 2] = hex[(got >> 4) & 15];
                    row[4 * j + 3] = hex[got & 15];
                }
                row[sizeof(row) - 1] = 0;
                ESP_LOGI(TAG, "MSP_SIGNAL_ROW khz=%d chunk=%u sck=%d mosi=%d y=%d x=%u rgb=%s",
                         actual_khz, chunk, sck, mosi, y, x, row);
            }
        }
    }
    ESP_LOGI(TAG, "MSP_SIGNAL_RESULT khz=%d chunk=%u sck=%d mosi=%d checked=%u bad=%u untouched=%u moved=%u first_bad=%u write_us=%u err=%s",
             actual_khz, chunk, sck, mosi, checked, bad, untouched, from_same_row,
             first_bad, write_us, esp_err_to_name(err));
    return err == ESP_OK && actual_khz == pixel_hz / 1000 && !bad && checked == SIGNAL_ROWS * WIDTH;
}

static void probe_check_soak(void)
{
    if (!soak_remaining || --soak_remaining % 8) return;
    const unsigned caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    uint8_t *raw = heap_caps_malloc(SWEEP_ROW_BYTES, caps);
    uint8_t *zero = heap_caps_calloc(SWEEP_ROW_BYTES, 1, caps);
    spi_device_handle_t reader = NULL;
    esp_err_t err = raw && zero ? probe_add_reader(&reader) : ESP_ERR_NO_MEM;
    const int rows[] = {0, INSET + (soak_remaining * 17) % (HEIGHT - 2 * INSET), HEIGHT - 1};
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]) && err == ESP_OK; ++i) {
        err = sweep_read_row(reader, rows[i], zero, raw);
        if (err != ESP_OK) break;
        make_line(rows[i]);
        for (unsigned x = 0; x < WIDTH; ++x) {
            const uint16_t want = (line_pixels[2 * x] << 8) | line_pixels[2 * x + 1];
            soak_bad += signal_color(raw + 1 + 3 * x) != want;
        }
        soak_pixels += WIDTH;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MSP_HOME_SOAK_READ err=%s", esp_err_to_name(err));
    }
    if (reader) spi_bus_remove_device(reader);
    heap_caps_free(raw);
    heap_caps_free(zero);
    if (!soak_remaining) {
        ESP_LOGI(TAG, "MSP_HOME_SOAK_DONE hz=%d frames=%d checked=%u bad=%u",
                 HOME_WRITE_HZ, SIGNAL_SOAK_FRAMES, soak_pixels, soak_bad);
    }
}

static unsigned signal_compare_idle(spi_device_handle_t port, spi_device_handle_t reader,
                                    gpio_drive_cap_t sck, gpio_drive_cap_t mosi,
                                    const uint8_t *zero, uint8_t *raw)
{
    unsigned passing = 0;
    ESP_LOGI(TAG, "MSP_SIGNAL_PHASE spi_mode=0 display=off");
    if (split_command(port, HOME_WRITE_HZ, 0x28, NULL, 0) != ESP_OK) return 0;
    vTaskDelay(pdMS_TO_TICKS(50));
    probe_status(reader);
    signal_case(port, reader, HOME_WRITE_HZ, WIDTH, sck, mosi, sck, mosi, zero, raw, false);
    passing += signal_case(port, reader, 80000000, WIDTH, sck, mosi, sck, mosi, zero, raw, false);
    passing += signal_case(port, reader, 80000000, 64, GPIO_DRIVE_CAP_3, GPIO_DRIVE_CAP_1,
                           sck, mosi, zero, raw, false);
    if (split_command(port, HOME_WRITE_HZ, 0x29, NULL, 0) != ESP_OK) return passing;
    vTaskDelay(pdMS_TO_TICKS(50));
    probe_status(reader);

    const spi_device_interface_config_t config = {
        .mode = 3, .clock_speed_hz = HOME_WRITE_HZ, .spics_io_num = -1, .queue_size = 1,
        .flags = SPI_DEVICE_NO_DUMMY,
    };
    spi_device_handle_t mode3 = NULL;
    if (spi_bus_add_device(SPI3_HOST, &config, &mode3) != ESP_OK) return passing;
    ESP_LOGI(TAG, "MSP_SIGNAL_PHASE spi_mode=3 display=on");
    if (signal_case(mode3, reader, HOME_WRITE_HZ, WIDTH, sck, mosi, sck, mosi, zero, raw, false)) {
        passing += signal_case(mode3, reader, 80000000, WIDTH, sck, mosi, sck, mosi, zero, raw, false);
        passing += signal_case(mode3, reader, 80000000, WIDTH, GPIO_DRIVE_CAP_3, GPIO_DRIVE_CAP_1,
                               sck, mosi, zero, raw, false);
        passing += signal_case(mode3, reader, 80000000, 64, GPIO_DRIVE_CAP_3, GPIO_DRIVE_CAP_1,
                               sck, mosi, zero, raw, false);
    }
    spi_bus_remove_device(mode3);
    return passing;
}

void msp2807_probe_signal(bool alternate)
{
    static const unsigned chunks[] = {WIDTH, 64, 16, 4, 2, 1};
    const unsigned caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    uint8_t *raw = heap_caps_malloc(SWEEP_ROW_BYTES, caps);
    uint8_t *zero = heap_caps_calloc(SWEEP_ROW_BYTES, 1, caps);
    spi_device_handle_t reader = NULL, port = NULL;
    gpio_drive_cap_t sck, mosi;
    int read_khz = 0;
    bool before = false, after = false;
    unsigned passing_80 = 0;

    msp2807_home_pause();
    probe_live_partial = false;
    probe_live_remaining = soak_remaining = 0;
    if (!writer || !raw || !zero || configure_pins() != ESP_OK ||
        gpio_get_drive_capability(SIGNAL_SCK, &sck) != ESP_OK ||
        gpio_get_drive_capability(SIGNAL_MOSI, &mosi) != ESP_OK ||
        probe_add_reader(&reader) != ESP_OK ||
        spi_device_get_actual_freq(reader, &read_khz) != ESP_OK || read_khz != 4000 ||
        sweep_add_writer(HOME_WRITE_HZ, &port) != ESP_OK) {
        goto finish;
    }
    gpio_set_level(EXT_BL, 1);
    if (sweep_reset_panel() != ESP_OK || probe_frame(PROBE_FULL, 0x0010) != ESP_OK) goto finish;
    probe_calibrate(reader);
    if (!probe_read_valid) goto finish;

    before = signal_case(port, reader, HOME_WRITE_HZ, WIDTH, sck, mosi, sck, mosi, zero, raw, true);
    if (!before) goto finish;
    if (alternate) {
        passing_80 = signal_compare_idle(port, reader, sck, mosi, zero, raw);
        goto control;
    }
    for (unsigned i = 0; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
        passing_80 += signal_case(port, reader, 80000000, chunks[i], sck, mosi, sck, mosi, zero, raw, true);
    }
    for (int a = GPIO_DRIVE_CAP_0; a <= GPIO_DRIVE_CAP_3; ++a) {
        for (int b = GPIO_DRIVE_CAP_0; b <= GPIO_DRIVE_CAP_3; ++b) {
            if (a == sck && b == mosi) continue;
            passing_80 += signal_case(port, reader, 80000000, WIDTH, a, b, sck, mosi, zero, raw, a == 3 && b == 1);
            vTaskDelay(1);
        }
    }
    for (unsigned i = 1; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
        passing_80 += signal_case(port, reader, 80000000, chunks[i], GPIO_DRIVE_CAP_3,
                                  GPIO_DRIVE_CAP_1, sck, mosi, zero, raw, true);
    }
control:
    ESP_LOGI(TAG, "MSP_SIGNAL_PHASE spi_mode=0 display=on");
    after = signal_case(port, reader, HOME_WRITE_HZ, WIDTH, sck, mosi, sck, mosi, zero, raw, false);
    if (after) {
        soak_pixels = soak_bad = 0;
        soak_remaining = SIGNAL_SOAK_FRAMES;
    }
finish:
    if (port) spi_bus_remove_device(port);
    if (reader) spi_bus_remove_device(reader);
    heap_caps_free(raw);
    heap_caps_free(zero);
    if (writer) sweep_reset_panel();
    ESP_LOGI(TAG, "MSP_SIGNAL_DONE read_khz=%d before=%u after=%u passing_80=%u",
             read_khz, before, after, passing_80);
}
