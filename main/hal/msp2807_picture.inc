/* Read the exact RGB565 pixels left in the external panel after both writes. */
#include "fonts.h"
#include <stdio.h>

static bool clock_picture_text(int x, int y, int top, int scale, const char *s)
{
    const int advance = 6 * scale;
    const int left = (WIDTH - ((int)strlen(s) * 6 - 1) * scale) / 2;
    if (x < left || y < top || y >= top + 7 * scale) return false;
    int index = (x - left) / advance, col = ((x - left) % advance) / scale;
    if (index >= (int)strlen(s) || col == 5) return false;
    const unsigned bits = font_rows[(s[index] - ' ') * 7 + (y - top) / scale];
    return (bits & (1u << (4 - col))) != 0;
}

static uint16_t clock_picture_color(int x, int y)
{
    static const uint16_t bars[] = {
        0xffff, 0xffe0, 0x07ff, 0x07e0, 0xf81f, 0xf800, 0x001f, 0x0000,
    };
    if (x < 3 || x >= WIDTH - 3 || y < 3 || y >= HEIGHT - 3) return 0xffff;
    if (y < 108) return bars[x / 40];
    if (y < 136) return ((x / 2) ^ (y / 2)) & 1 ? 0xaaaa : 0x5555;
    if (y == 140 || y == 205) return 0x4b5b;
    if (clock_picture_text(x, y, 152, 3, "SPI WRITE TEST")) return 0xffff;
    if (clock_picture_text(x, y, 183, 2, "MSP2807 RGB565")) return 0x7dff;
    if (y > 210 && y < 231) return ((x / 5) ^ (y / 5)) & 1 ? 0x07ff : 0xf81f;
    return 0x1105;
}

static esp_err_t clock_picture_write(spi_device_handle_t port)
{
    esp_err_t err = spi_device_acquire_bus(port, portMAX_DELAY);
    if (err != ESP_OK) return err;
    err = sweep_window(port, 0, HEIGHT - 1);
    if (err == ESP_OK) {
        const uint8_t cmd = 0x2c;
        gpio_set_level(EXT_CS, 0);
        gpio_set_level(EXT_DC, 0);
        err = send(port, &cmd, 1);
        gpio_set_level(EXT_DC, 1);
        for (int y = 0; y < HEIGHT && err == ESP_OK; ++y) {
            for (int x = 0; x < WIDTH; ++x) {
                uint16_t c = clock_picture_color(x, y);
                line_pixels[x * 2] = c >> 8;
                line_pixels[x * 2 + 1] = c & 255;
            }
            err = send(port, line_pixels, sizeof(line_pixels));
        }
        gpio_set_level(EXT_CS, 1);
    }
    spi_device_release_bus(port);
    return err;
}

static esp_err_t clock_picture_grab(int label, spi_device_handle_t reader,
                                   const uint8_t *zero, uint8_t *raw)
{
    static const char hex[] = "0123456789abcdef";
    unsigned mismatches = 0;
    /* Send two passes with row numbers so a dropped console line is recoverable. */
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = 0; y < HEIGHT; ++y) {
            esp_err_t err = sweep_read_row(reader, y, zero, raw);
            if (err != ESP_OK) return err;
            char line[32 + 4 * WIDTH + 1];
            int header = snprintf(line, sizeof(line), "MSP80_ROW %d %d ", label, y);
            char *out = line + header;
            for (int x = 0; x < WIDTH; ++x) {
                const uint8_t *b = raw + 1 + x * 3;
                uint16_t c = ((b[0] & 0xf8) << 8) | ((b[1] & 0xfc) << 3) | (b[2] >> 3);
                if (probe_swap_rb) c = swap_rb(c);
                if (!pass && c != clock_picture_color(x, y)) ++mismatches;
                for (int shift = 12; shift >= 0; shift -= 4) *out++ = hex[(c >> shift) & 15];
            }
            *out++ = '\n';
            fwrite(line, 1, out - line, stdout);
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    ESP_LOGI(TAG, "MSP80_IMAGE actual_khz=%d pixels=%d mismatches=%u",
             label, WIDTH * HEIGHT, mismatches);
    return ESP_OK;
}

void msp2807_probe_picture(void)
{
    const unsigned caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    uint8_t *raw = heap_caps_malloc(SWEEP_ROW_BYTES, caps);
    uint8_t *zero = heap_caps_calloc(SWEEP_ROW_BYTES, 1, caps);
    spi_device_handle_t reader = NULL;
    int read_khz = 0;
    esp_err_t err = ESP_ERR_INVALID_STATE;

    msp2807_home_pause();
    probe_live_partial = false;
    probe_live_remaining = 0;
    if (!writer || !raw || !zero || configure_pins() != ESP_OK ||
        probe_add_reader(&reader) != ESP_OK ||
        spi_device_get_actual_freq(reader, &read_khz) != ESP_OK || read_khz != 4000) {
        goto finish;
    }
    gpio_set_level(EXT_BL, 1);
    err = sweep_reset_panel();
    if (err == ESP_OK) err = probe_frame(PROBE_FULL, 0x0010);
    if (err != ESP_OK) goto finish;
    probe_calibrate(reader);
    if (!probe_read_valid) {
        err = ESP_ERR_INVALID_RESPONSE;
        goto finish;
    }

    const int speeds[] = {40000000, 80000000};
    for (unsigned i = 0; i < sizeof(speeds) / sizeof(speeds[0]); ++i) {
        spi_device_handle_t port = NULL;
        int actual_khz = 0;
        err = sweep_reset_panel();
        if (err == ESP_OK) err = probe_frame(PROBE_FULL, 0x0010);
        if (err == ESP_OK) err = sweep_add_writer(speeds[i], &port);
        if (err == ESP_OK) err = spi_device_get_actual_freq(port, &actual_khz);
        if (err == ESP_OK) err = clock_picture_write(port);
        if (port) {
            esp_err_t removed = spi_bus_remove_device(port);
            if (err == ESP_OK) err = removed;
        }
        if (err != ESP_OK) break;
        ESP_LOGI(TAG, "MSP80_SHOW actual_khz=%d read_khz=%d", actual_khz, read_khz);
        err = clock_picture_grab(actual_khz, reader, zero, raw);
        if (err != ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(i == 0 ? 400 : 8000));
    }

finish:
    if (reader) spi_bus_remove_device(reader);
    heap_caps_free(raw);
    heap_caps_free(zero);
    if (writer) sweep_reset_panel();
    ESP_LOGI(TAG, "MSP80_DONE err=%s", esp_err_to_name(err));
}
