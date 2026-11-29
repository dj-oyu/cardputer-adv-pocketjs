/* Separate address/RAMWR command timing from the pixel clock. */
static esp_err_t split_tx(spi_device_handle_t port, int hz, const void *data, size_t count)
{
    spi_transaction_t txn = {
        .length = count * 8, .tx_buffer = data, .override_freq_hz = hz,
    };
    return spi_device_polling_transmit(port, &txn);
}

static esp_err_t split_command(spi_device_handle_t port, int hz, uint8_t cmd,
                                const uint8_t *param, size_t count)
{
    gpio_set_level(EXT_CS, 0);
    gpio_set_level(EXT_DC, 0);
    esp_err_t err = split_tx(port, hz, &cmd, 1);
    if (err == ESP_OK && count) {
        gpio_set_level(EXT_DC, 1);
        err = split_tx(port, hz, param, count);
    }
    gpio_set_level(EXT_CS, 1);
    return err;
}

static esp_err_t split_write_rows(spi_device_handle_t port, int cmd_hz, int pixel_hz,
                                  unsigned seed, int top, int end)
{
    const uint8_t cols[] = {0, 0, (WIDTH - 1) >> 8, (WIDTH - 1) & 255};
    const uint8_t rows[] = {0, top, 0, end - 1};
    esp_err_t err = split_command(port, cmd_hz, 0x2a, cols, sizeof(cols));
    if (err == ESP_OK) err = split_command(port, cmd_hz, 0x2b, rows, sizeof(rows));
    if (err != ESP_OK) return err;

    const uint8_t cmd = 0x2c;
    gpio_set_level(EXT_CS, 0);
    gpio_set_level(EXT_DC, 0);
    err = split_tx(port, cmd_hz, &cmd, 1);
    gpio_set_level(EXT_DC, 1);
    for (int y = top; y < end && err == ESP_OK; ++y) {
        for (int x = 0; x < WIDTH; ++x) {
            uint16_t color = sweep_pattern(x, y, seed);
            line_pixels[2 * x] = color >> 8;
            line_pixels[2 * x + 1] = color & 255;
        }
        err = split_tx(port, pixel_hz, line_pixels, sizeof(line_pixels));
    }
    gpio_set_level(EXT_CS, 1);
    return err;
}

static bool split_case(const char *name, int cmd_hz, int pixel_hz, bool readdress,
                       unsigned frames, spi_device_handle_t reader, const uint8_t *zero,
                       uint8_t *raw)
{
    spi_device_handle_t port = NULL;
    esp_err_t err = sweep_reset_panel();
    if (err == ESP_OK) err = sweep_add_writer(cmd_hz, &port);
    ESP_LOGI(TAG, "MSP_SPLIT_BEGIN mode=%s cmd_hz=%d pixel_hz=%d per_row=%u frames=%u",
             name, cmd_hz, pixel_hz, readdress, frames);

    unsigned base_seed = 0, bad = 0, pixels = 0, bad_rows = 0, n = 0;
    int actual_pixel = 0;
    for (; n < frames && err == ESP_OK; ++n) {
        const unsigned seed = 77u + n;
        const bool partial = n & 1;
        const int top = partial ? INSET : 0, end = partial ? HEIGHT - INSET : HEIGHT;
        if (!partial) base_seed = seed;
        err = spi_device_acquire_bus(port, portMAX_DELAY);
        if (err != ESP_OK) break;
        if (readdress) {
            for (int y = top; y < end && err == ESP_OK; ++y) {
                err = split_write_rows(port, cmd_hz, pixel_hz, seed, y, y + 1);
            }
        } else {
            err = split_write_rows(port, cmd_hz, pixel_hz, seed, top, end);
        }
        if (err == ESP_OK) err = spi_device_get_actual_freq(port, &actual_pixel);
        spi_device_release_bus(port);
        if (err != ESP_OK) break;
        for (int y = 0; y < HEIGHT && err == ESP_OK; ++y) {
            err = sweep_read_row(reader, y, zero, raw);
            if (err != ESP_OK) break;
            const unsigned row_seed = partial && y >= INSET && y < HEIGHT - INSET ? seed : base_seed;
            unsigned row_bad = 0;
            for (int x = 0; x < WIDTH; ++x) {
                const uint8_t *p = raw + 1 + 3*x;
                uint16_t got = ((p[0] & 0xf8) << 8) | ((p[1] & 0xfc) << 3) | (p[2] >> 3);
                if (probe_swap_rb) got = swap_rb(got);
                row_bad += got != sweep_pattern(x, y, row_seed);
            }
            bad_rows += row_bad != 0;
            bad += row_bad;
            pixels += WIDTH;
            if ((y & 31) == 31) vTaskDelay(1);
        }
    }
    if (port) {
        esp_err_t removed = spi_bus_remove_device(port);
        if (err == ESP_OK) err = removed;
    }
    ESP_LOGI(TAG, "MSP_SPLIT_RESULT mode=%s actual_pixel_khz=%d frames=%u pixels=%u bad=%u bad_rows=%u err=%s",
             name, actual_pixel, n, pixels, bad, bad_rows, esp_err_to_name(err));
    return err == ESP_OK && actual_pixel == pixel_hz / 1000 && pixels == frames * WIDTH * HEIGHT && bad == 0;
}

void msp2807_probe_split(void)
{
    const unsigned caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    uint8_t *raw = heap_caps_malloc(SWEEP_ROW_BYTES, caps);
    uint8_t *zero = heap_caps_calloc(SWEEP_ROW_BYTES, 1, caps);
    spi_device_handle_t reader = NULL;
    int read_khz = 0;
    bool before = false, after = false, split = false, readdress = false;

    msp2807_home_pause();
    probe_live_partial = false;
    probe_live_remaining = 0;
    if (!writer || !raw || !zero || configure_pins() != ESP_OK ||
        probe_add_reader(&reader) != ESP_OK ||
        spi_device_get_actual_freq(reader, &read_khz) != ESP_OK || read_khz != 4000) {
        goto finish;
    }
    gpio_set_level(EXT_BL, 1);
    if (sweep_reset_panel() != ESP_OK || probe_frame(PROBE_FULL, 0x0010) != ESP_OK) goto finish;
    probe_calibrate(reader);
    if (!probe_read_valid) goto finish;
    before = split_case("all40", 40000000, 40000000, false, 4, reader, zero, raw);
    if (!before) goto finish;
    (void)split_case("all80", 80000000, 80000000, false, 4, reader, zero, raw);
    split = split_case("cmd40_pixel80", 40000000, 80000000, false, 4, reader, zero, raw);
    readdress = split_case("row_cmd40_pixel80", 40000000, 80000000, true, 4, reader, zero, raw);
    if (split || readdress) {
        bool rows = !split;
        bool repeat = split_case(rows ? "repeat_rows" : "repeat_split", 40000000, 80000000,
                                 rows, 24, reader, zero, raw);
        if (rows) readdress = repeat;
        else split = repeat;
    }
    after = split_case("recover40", 40000000, 40000000, false, 4, reader, zero, raw);
finish:
    if (reader) spi_bus_remove_device(reader);
    heap_caps_free(raw);
    heap_caps_free(zero);
    if (writer) sweep_reset_panel();
    ESP_LOGI(TAG, "MSP_SPLIT_DONE read_khz=%d before=%u after=%u split=%u readdress=%u",
             read_khz, before, after, split, readdress);
}
