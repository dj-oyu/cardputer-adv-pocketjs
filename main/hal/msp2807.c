#include "msp2807.h"
#include "board.h"

#include <string.h>
#if defined(MSP2807_HOME_ANIMATION) || defined(MSP2807_HOME_RATE_LAB)
#include <stdatomic.h>
#endif
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

enum { EXT_CS = 5, EXT_RST = 3, EXT_DC = 6, EXT_BL = 4, SD_CS = 12 };
enum { WIDTH = 320, HEIGHT = 240, INSET = 30, SCENE_HEIGHT = HEIGHT - 2 * INSET };
enum { UPDATE_US = 50000, MEMORY_RETRY_US = 1000000 };
enum { PANEL_INIT_HZ = 10000000, HOME_WRITE_HZ = 40000000 };
static const char *const TAG = "msp2807";

_Static_assert(LCD_W * 4 == WIDTH * 3, "horizontal resize must be 4:3");
_Static_assert(LCD_H * 4 == (HEIGHT - INSET * 2) * 3, "vertical resize must be 4:3");

static SemaphoreHandle_t available;
static TaskHandle_t writer;
#ifdef MSP2807_HOME_ANIMATION
static atomic_bool animation_active;
static atomic_uint requested_scene = MSP2807_FLOWER;
static atomic_int requested_tilt_x;
static msp2807_scene animation_scene = MSP2807_FLOWER;
static int64_t animation_last_us;
static uint64_t animation_elapsed_us;
#else
/* The UI hands its snapshot to the writer with the token held. */
static uint16_t *snapshot;
static int sample_step, sample_width;
static int64_t next_frame_us;
#endif
static bool needs_full_frame = true;
#ifdef MSP2807_HOME_ANIMATION
static bool scrolling;
#endif
static unsigned session_frames;
#ifdef MSP2807_LAB
static bool probe_live_partial;
static void probe_check_live(void);
static void probe_check_soak(void);
#endif
#ifdef MSP2807_HOME_ANIMATION
static WORD_ALIGNED_ATTR union {
    uint8_t pixels[WIDTH * 2];
    uint32_t pairs[WIDTH / 2];
} animation_line;
#define line_pixels animation_line.pixels
#else
static WORD_ALIGNED_ATTR uint8_t line_pixels[WIDTH * 2];
#endif
#ifdef MSP2807_HOME_RATE_LAB
static atomic_uint home_interval_us = UPDATE_US;
static atomic_uint home_slots, home_timer_skips, home_writer_skips;
static void measure_home_rate(int64_t completed, unsigned write_us, esp_err_t err);
#endif

static unsigned frame_interval_us(void)
{
#ifdef MSP2807_HOME_RATE_LAB
    return atomic_load(&home_interval_us);
#else
    return UPDATE_US;
#endif
}

static esp_err_t send(spi_device_handle_t spi, const void *data, size_t bytes)
{
    spi_transaction_t txn = { .length = bytes * 8, .tx_buffer = data };
    return spi_device_polling_transmit(spi, &txn);
}

static esp_err_t command(spi_device_handle_t spi, uint8_t cmd,
                         const uint8_t *data, size_t bytes)
{
    gpio_set_level(EXT_CS, 0);
    gpio_set_level(EXT_DC, 0);
    esp_err_t err = send(spi, &cmd, 1);
    if (err == ESP_OK && bytes) {
        gpio_set_level(EXT_DC, 1);
        err = send(spi, data, bytes);
    }
    gpio_set_level(EXT_CS, 1);
    return err;
}

static esp_err_t init_panel(spi_device_handle_t spi)
{
    static const struct {
        uint8_t cmd, length, delay_ms, data[15];
    } init[] = {
        {0x01, 0, 150, {0}},
        {0xcf, 3, 0, {0x00, 0xc1, 0x30}},
        {0xed, 4, 0, {0x64, 0x03, 0x12, 0x81}},
        {0xe8, 3, 0, {0x85, 0x00, 0x78}},
        {0xcb, 5, 0, {0x39, 0x2c, 0x00, 0x34, 0x02}},
        {0xf7, 1, 0, {0x20}},
        {0xea, 2, 0, {0x00, 0x00}},
        {0xc0, 1, 0, {0x23}},
        {0xc1, 1, 0, {0x10}},
        {0xc5, 2, 0, {0x3e, 0x28}},
        {0xc7, 1, 0, {0x86}},
        {0x36, 1, 0, {0xe8}}, // landscape rotated 180 degrees, BGR
        {0x3a, 1, 0, {0x55}}, // RGB565
        {0xb1, 2, 0, {0x00, 0x18}},
        {0xb6, 3, 0, {0x08, 0x82, 0x27}},
        {0xf2, 1, 0, {0x00}},
        {0x26, 1, 0, {0x01}},
        {0xe0, 15, 0, {0x0f,0x31,0x2b,0x0c,0x0e,0x08,0x4e,0xf1,0x37,0x07,0x10,0x03,0x0e,0x09,0x00}},
        {0xe1, 15, 0, {0x00,0x0e,0x14,0x03,0x11,0x07,0x31,0xc1,0x48,0x08,0x0f,0x0c,0x31,0x36,0x0f}},
        {0x11, 0, 150, {0}},
        {0x29, 0, 30, {0}},
    };
    gpio_set_level(EXT_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(EXT_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(150));
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]); ++i) {
        esp_err_t err = command(spi, init[i].cmd, init[i].data, init[i].length);
        if (err != ESP_OK) return err;
        if (init[i].delay_ms) vTaskDelay(pdMS_TO_TICKS(init[i].delay_ms));
    }
    return ESP_OK;
}

static esp_err_t configure_pins(void)
{
    const gpio_config_t pins = {
        .pin_bit_mask = (1ULL << EXT_CS) | (1ULL << EXT_RST) |
                        (1ULL << EXT_DC) | (1ULL << EXT_BL),
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&pins);
    if (err == ESP_OK) err = gpio_set_level(EXT_CS, 1);
    if (err == ESP_OK) err = gpio_set_level(EXT_RST, 1);
    if (err == ESP_OK) err = gpio_input_enable(EXT_BL);
    return err;
}

static esp_err_t add_panel(spi_device_handle_t *panel, int clock_hz)
{
    const spi_device_interface_config_t config = {
        .mode = 0, .clock_speed_hz = clock_hz, .spics_io_num = -1, .queue_size = 1,
    };
    return spi_bus_add_device(SPI3_HOST, &config, panel);
}

#ifdef MSP2807_HOME_ANIMATION
#include "msp2807_flower_animation.inc"
#include "msp2807_silhouette_scenes.inc"
#include "msp2807_home_clock.inc"

static void make_line(int y)
{
    if (animation_scene == MSP2807_FLOWER) paint_flower_line(y);
    else paint_other_scene_line(y);
    paint_home_clock(y);
}
#else
/* Exactly 4:3 in each dimension. Choose the nearest source pixel and write
 * RGB565 most significant byte first without a second full-frame buffer. */
static void make_line(int y)
{
    if (y < INSET || y >= HEIGHT - INSET) {
        const int edge_y = y < INSET ? y : HEIGHT - 1 - y;
        for (int x = 0; x < WIDTH; ++x) {
            const int edge_x = x < WIDTH / 2 ? x : WIDTH - 1 - x;
            uint16_t color = 0x1105;
            if (edge_y == INSET - 1) color = 0x4b5b;
            if (edge_y == 7 && edge_x >= 12) color = 0x2a4e;
            if (edge_x >= 12 && edge_x < 52 && (edge_y == 7 || edge_y == 8)) {
                color = 0x4b5b;
            }
            if (edge_x >= 12 && edge_x < 14 && edge_y >= 8 && edge_y < 16) {
                color = 0x4b5b;
            }
            line_pixels[2 * x] = color >> 8;
            line_pixels[2 * x + 1] = color & 255;
        }
        return;
    }
    const int source_y = (y - INSET) * 3 / (4 * sample_step);
    const uint16_t *src = snapshot + source_y * sample_width;
    uint8_t *out = line_pixels;
    for (int x = 0; x < WIDTH; ++x) {
        uint16_t color = src[x * 3 / (4 * sample_step)];
        *out++ = color >> 8;
        *out++ = color & 255;
    }
}
#endif

/* SPI command and address phases send these short fields without setting up
 * a DMA data transfer. The LCD still needs separate D/C levels for each. */
static esp_err_t send_window_command(spi_device_handle_t panel, uint8_t cmd)
{
    spi_transaction_ext_t txn = {
        .base = {.flags = SPI_TRANS_VARIABLE_CMD, .cmd = cmd},
        .command_bits = 8,
    };
    return spi_device_polling_transmit(panel, &txn.base);
}

static esp_err_t set_window_axis(spi_device_handle_t panel, uint8_t cmd,
                                uint16_t first, uint16_t last)
{
    gpio_set_level(EXT_CS, 0);
    gpio_set_level(EXT_DC, 0);
    esp_err_t err = send_window_command(panel, cmd);
    if (err == ESP_OK) {
        spi_transaction_ext_t txn = {
            .base = {.flags = SPI_TRANS_VARIABLE_ADDR, .addr = ((uint32_t)first << 16) | last},
            .address_bits = 32,
        };
        gpio_set_level(EXT_DC, 1);
        err = spi_device_polling_transmit(panel, &txn.base);
    }
    gpio_set_level(EXT_CS, 1);
    return err;
}

/* One window and one RAMWR. Keep CS low until the last pixel transfer. */
static esp_err_t begin_pixel_window(spi_device_handle_t panel, int left, int right,
                                    int top, int bottom)
{
    esp_err_t err = set_window_axis(panel, 0x2a, left, right - 1);
    if (err == ESP_OK) err = set_window_axis(panel, 0x2b, top, bottom - 1);
    if (err != ESP_OK) return err;

    gpio_set_level(EXT_CS, 0);
    gpio_set_level(EXT_DC, 0);
    err = send_window_command(panel, 0x2c);
    gpio_set_level(EXT_DC, 1);
    return err;
}

static esp_err_t begin_pixel_write(spi_device_handle_t panel, int top, int bottom)
{
    return begin_pixel_window(panel, 0, WIDTH, top, bottom);
}

static esp_err_t paint_frame(spi_device_handle_t panel)
{
    int top = 0, bottom = HEIGHT;
#ifdef MSP2807_LAB
    if (probe_live_partial && !needs_full_frame) {
        top = INSET;
        bottom = HEIGHT - INSET;
    }
#endif
    esp_err_t err = begin_pixel_write(panel, top, bottom);
    for (int y = top; y < bottom && err == ESP_OK; ++y) {
        make_line(y);
        err = send(panel, line_pixels, sizeof(line_pixels));
    }
    gpio_set_level(EXT_CS, 1);
    return err;
}

static esp_err_t prepare_panel(spi_device_handle_t panel)
{
#ifdef MSP2807_HOME_ANIMATION
    if (scrolling) {
        esp_err_t err = command(panel, 0x13, NULL, 0);
        if (err != ESP_OK) return err;
        scrolling = false;
    }
#endif
    if (!needs_full_frame) return ESP_OK;
    const uint8_t orientation = 0xe8;
    const uint8_t rgb565 = 0x55;
    esp_err_t err = command(panel, 0x36, &orientation, 1);
    if (err == ESP_OK) err = command(panel, 0x3a, &rgb565, 1);
    if (err == ESP_OK) err = command(panel, 0x29, NULL, 0);
    return err;
}

static struct {
    spi_device_handle_t panel;
    uint32_t generation, displayed_generation;
    int full_rows;
    bool active, full, native, displayed_native;
    esp_err_t error;
    int64_t retry_at;
} mirror;

bool msp2807_mirror_ready(void)
{
    return writer != NULL;
}

static bool begin_foreground(uint32_t generation, bool native)
{
    if (!msp2807_mirror_ready() || esp_timer_get_time() < mirror.retry_at) return false;
#ifdef MSP2807_HOME_ANIMATION
    if (atomic_load(&animation_active)) return false;
#else
    if (snapshot) return false;
#endif
    xSemaphoreTake(available, portMAX_DELAY);
    mirror.generation = generation;
    mirror.full = needs_full_frame || mirror.displayed_generation != generation ||
                  mirror.displayed_native != native;
    mirror.full_rows = 0;
    mirror.error = ESP_OK;
    mirror.native = native;
    mirror.active = true;
    return true;
}

bool msp2807_mirror_begin(uint32_t generation)
{
    return begin_foreground(generation, false);
}

bool msp2807_native_scene_begin(uint32_t generation)
{
    return begin_foreground(generation, true);
}

bool msp2807_mirror_full(void)
{
    return mirror.active && mirror.full;
}

bool msp2807_mirror_retry_due(void)
{
    return mirror.retry_at && esp_timer_get_time() >= mirror.retry_at;
}

static esp_err_t mirror_clear_rows(spi_device_handle_t panel, int top, int bottom)
{
    memset(line_pixels, 0, sizeof(line_pixels));
    esp_err_t err = begin_pixel_write(panel, top, bottom);
    for (int y = top; y < bottom && err == ESP_OK; ++y)
        err = send(panel, line_pixels, sizeof(line_pixels));
    gpio_set_level(EXT_CS, 1);
    return err;
}

void msp2807_mirror_rect(int x, int y, int cols, int rows, const uint16_t *pixels, int stride)
{
    if (!mirror.active || mirror.error != ESP_OK) return;
    const bool first = mirror.panel == NULL;
    if (mirror.full) {
        // Only accept a repair after the source has supplied every full row.
        if (x != 0 || cols != (mirror.native ? WIDTH : LCD_W) || y != mirror.full_rows) return;
        mirror.full_rows += rows;
    }
    esp_err_t err = ESP_OK;
    if (first && needs_full_frame) err = configure_pins();
    if (first && err == ESP_OK) err = add_panel(&mirror.panel, HOME_WRITE_HZ);
    if (err == ESP_OK) err = spi_device_acquire_bus(mirror.panel, portMAX_DELAY);
    if (err != ESP_OK) {
        mirror.error = err;
        return;
    }
    if (first) err = prepare_panel(mirror.panel);
    if (first && mirror.full && err == ESP_OK)
        err = mirror_clear_rows(mirror.panel, 0, INSET);
    if (first && mirror.full && err == ESP_OK)
        err = mirror_clear_rows(mirror.panel, HEIGHT - INSET, HEIGHT);

    // Output pixel p samples source floor(3*p/4). Use the inverse bounds
    // so adjacent dirty rectangles update exactly the same pixels as a full frame.
    const int left = mirror.native ? x : (x * 4 + 2) / 3;
    const int right = mirror.native ? x + cols : ((x + cols) * 4 + 2) / 3;
    const int top = mirror.native ? y : (y * 4 + 2) / 3;
    const int bottom = mirror.native ? y + rows : ((y + rows) * 4 + 2) / 3;
    if (err == ESP_OK) err = begin_pixel_window(mirror.panel, left, right, INSET + top, INSET + bottom);
    int scaled_row = -1;
    for (int py = top; py < bottom && err == ESP_OK; ++py) {
        const int row = (mirror.native ? py : py * 3 / 4) - y;
        if (row != scaled_row) {
            const uint16_t *src = pixels + row * stride;
            uint8_t *out = line_pixels;
            if (mirror.native) {
                for (int i = 0; i < cols; ++i) {
                    const uint16_t color = src[i];
                    *out++ = color >> 8;
                    *out++ = color & 255;
                }
            } else {
                for (int px = left; px < right; ++px) {
                    const uint16_t color = src[px * 3 / 4 - x];
                    *out++ = color >> 8;
                    *out++ = color & 255;
                }
            }
            scaled_row = row;
        }
        err = send(mirror.panel, line_pixels, (size_t)(right - left) * 2);
    }
    gpio_set_level(EXT_CS, 1);
    spi_device_release_bus(mirror.panel);
    mirror.error = err;
}

bool msp2807_mirror_end(bool accepted)
{
    if (!mirror.active) return false;
    esp_err_t err = mirror.error;
    const bool complete_rows = !mirror.full ||
                               mirror.full_rows == (mirror.native ? SCENE_HEIGHT : LCD_H);
    if (mirror.panel) {
        const esp_err_t removed = spi_bus_remove_device(mirror.panel);
        if (err == ESP_OK) err = removed;
        mirror.panel = NULL;
        if (err == ESP_OK && accepted && complete_rows)
            err = gpio_set_level(EXT_BL, 1);
    }
    if (err != ESP_OK) {
        mirror.retry_at = esp_timer_get_time() + MEMORY_RETRY_US;
        ESP_LOGW(TAG, "Mirror SPI error: %s", esp_err_to_name(err));
    }
    needs_full_frame = err != ESP_OK || !accepted || !complete_rows;
    if (!needs_full_frame) {
        mirror.displayed_generation = mirror.generation;
        mirror.displayed_native = mirror.native;
        mirror.retry_at = 0;
    }
    const bool completed = !needs_full_frame;
    mirror.active = false;
    xSemaphoreGive(available);
    return completed;
}

static esp_err_t show_frame(void)
{
    spi_device_handle_t panel = NULL;
    esp_err_t err = ESP_OK;
    if (needs_full_frame) err = configure_pins();
    if (err == ESP_OK) err = add_panel(&panel, HOME_WRITE_HZ);
    if (err != ESP_OK) return err;

    err = spi_device_acquire_bus(panel, portMAX_DELAY);
    if (err == ESP_OK) {
        err = prepare_panel(panel);
        if (err == ESP_OK) err = paint_frame(panel);
        spi_device_release_bus(panel);
    }
    esp_err_t remove_err = spi_bus_remove_device(panel);
    if (err == ESP_OK) err = remove_err;
    if (err == ESP_OK) err = gpio_set_level(EXT_BL, 1);
    return err;
}

#ifdef MSP2807_HOME_ANIMATION
enum { SURFACE_STRIP_ROWS = 4 };
_Static_assert((int)WIDTH == MSP2807_WIDTH && (int)HEIGHT == MSP2807_HEIGHT, "surface dimensions");
_Static_assert(MSP2807_BAND_H % SURFACE_STRIP_ROWS == 0, "whole strips per band");

bool msp2807_surface_ready(void)
{
    return msp2807_mirror_ready();
}

static esp_err_t paint_surface_rows(spi_device_handle_t panel, int y, int bottom,
                                    msp2807_draw_strip draw)
{
    WORD_ALIGNED_ATTR uint16_t pixels[WIDTH * SURFACE_STRIP_ROWS];
    esp_err_t err = begin_pixel_write(panel, y, bottom);
    for (; y < bottom && err == ESP_OK; y += SURFACE_STRIP_ROWS) {
        const int count = bottom - y < SURFACE_STRIP_ROWS ? bottom - y : SURFACE_STRIP_ROWS;
        draw(pixels, y, count);
        for (unsigned i = 0; i < WIDTH * count; i++) pixels[i] = __builtin_bswap16(pixels[i]);
        err = send(panel, pixels, WIDTH * count * sizeof(*pixels));
    }
    gpio_set_level(EXT_CS, 1);
    return err;
}

static esp_err_t paint_surface_bands(spi_device_handle_t panel, uint32_t bands,
                                     msp2807_draw_strip draw)
{
    esp_err_t err = ESP_OK;
    while (bands && err == ESP_OK) {
        const unsigned first = __builtin_ctz(bands);
        unsigned end = first;
        do { bands &= ~(1u << end++); } while (bands & (1u << end));
        err = paint_surface_rows(panel, first * MSP2807_BAND_H, end * MSP2807_BAND_H, draw);
    }
    return err;
}

/* The calling UI task supplies each strip before its polling write. The
 * controller keeps the image after the caller stops presenting. */
static bool present_surface(uint32_t bands, int y, int bottom, msp2807_draw_strip draw)
{
    if (!writer || atomic_load(&animation_active)) return false;
    xSemaphoreTake(available, portMAX_DELAY);
    if (!bands && needs_full_frame) {
        xSemaphoreGive(available);
        return false;
    }
    spi_device_handle_t panel = NULL;
    esp_err_t err = needs_full_frame ? configure_pins() : ESP_OK;
    if (err == ESP_OK) err = add_panel(&panel, HOME_WRITE_HZ);
    if (err == ESP_OK) err = spi_device_acquire_bus(panel, portMAX_DELAY);
    if (err == ESP_OK) {
        if (needs_full_frame) bands = MSP2807_ALL_BANDS;
        err = prepare_panel(panel);
        if (err == ESP_OK)
            err = bands ? paint_surface_bands(panel, bands, draw) :
                          paint_surface_rows(panel, y, bottom, draw);
        spi_device_release_bus(panel);
    }
    if (panel) {
        const esp_err_t removed = spi_bus_remove_device(panel);
        if (err == ESP_OK) err = removed;
    }
    if (err == ESP_OK) err = gpio_set_level(EXT_BL, 1);
    needs_full_frame = err != ESP_OK;
    xSemaphoreGive(available);
    if (err != ESP_OK) ESP_LOGW(TAG, "External surface SPI error: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

bool msp2807_present_bands(uint32_t bands, msp2807_draw_strip draw)
{
    bands &= MSP2807_ALL_BANDS;
    return !bands || present_surface(bands, 0, 0, draw);
}

bool msp2807_present_rows(int y, int rows, msp2807_draw_strip draw)
{
    return y >= 0 && y < HEIGHT && rows > 0 && rows <= HEIGHT - y &&
           present_surface(0, y, y + rows, draw);
}

bool msp2807_scroll_x(unsigned shift, unsigned x, unsigned y, unsigned width,
                      unsigned height, const uint16_t *pixels)
{
    if (!writer || atomic_load(&animation_active) || shift >= WIDTH ||
        x >= WIDTH || !width || width > WIDTH ||
        y >= HEIGHT || !height || height > HEIGHT - y) return false;
    xSemaphoreTake(available, portMAX_DELAY);
    if (needs_full_frame) {
        xSemaphoreGive(available);
        return false;
    }
    spi_device_handle_t panel = NULL;
    esp_err_t err = add_panel(&panel, HOME_WRITE_HZ);
    if (err == ESP_OK) err = spi_device_acquire_bus(panel, portMAX_DELAY);
    if (err == ESP_OK) {
        if (!scrolling) {
            const uint8_t definition[] = {0, 0, WIDTH >> 8, WIDTH & 255, 0, 0};
            err = command(panel, 0x33, definition, sizeof(definition));
            if (err == ESP_OK) scrolling = true;
        }
        for (unsigned src = 0; src < width && err == ESP_OK; x = 0) {
            unsigned columns = width - src;
            if (columns > WIDTH - x) columns = WIDTH - x;
            err = begin_pixel_window(panel, x, x + columns, y, y + height);
            WORD_ALIGNED_ATTR uint16_t rows[WIDTH * SURFACE_STRIP_ROWS];
            for (unsigned row = 0; row < height && err == ESP_OK;) {
                unsigned count = height - row;
                if (count > SURFACE_STRIP_ROWS) count = SURFACE_STRIP_ROWS;
                for (unsigned dy = 0; dy < count; dy++)
                    for (unsigned col = 0; col < columns; col++)
                        rows[dy * columns + col] = __builtin_bswap16(
                            pixels[(row + dy) * width + src + col]);
                err = send(panel, rows, columns * count * sizeof(*rows));
                row += count;
            }
            gpio_set_level(EXT_CS, 1);
            src += columns;
        }
        if (err == ESP_OK) {
            // MADCTL=0xe8 maps logical x in reverse onto physical gate rows.
            unsigned row = shift ? WIDTH - shift : 0;
            const uint8_t start[] = {row >> 8, row & 255};
            err = command(panel, 0x37, start, sizeof(start));
        }
        spi_device_release_bus(panel);
    }
    if (panel) {
        const esp_err_t removed = spi_bus_remove_device(panel);
        if (err == ESP_OK) err = removed;
    }
    needs_full_frame = err != ESP_OK;
    xSemaphoreGive(available);
    if (err != ESP_OK) ESP_LOGW(TAG, "External scroll SPI error: %s", esp_err_to_name(err));
    return err == ESP_OK;
}
#endif

static void render_home_frame(void)
{
    const int64_t began = esp_timer_get_time();
#ifdef MSP2807_HOME_ANIMATION
    const msp2807_scene next = atomic_load(&requested_scene);
    if (next != animation_scene) {
        animation_scene = next;
        animation_elapsed_us = 0;
        animation_last_us = 0;
        session_frames = 0;
        prepare_scene_gradient();
    }
    if (animation_last_us) animation_elapsed_us += began - animation_last_us;
    animation_last_us = began;
    if (animation_scene == MSP2807_FLOWER) garden_prepare(animation_elapsed_us);
    else prepare_other_scene(animation_elapsed_us, atomic_load(&requested_tilt_x));
    refresh_home_clock(began);
#endif
    esp_err_t err = show_frame();
    const unsigned write_us = (unsigned)(esp_timer_get_time() - began);
    needs_full_frame = (err != ESP_OK);
#ifdef MSP2807_HOME_RATE_LAB
    measure_home_rate(began + write_us, write_us, err);
#endif
    if (err == ESP_OK) {
#ifdef MSP2807_LAB
        probe_check_live();
        probe_check_soak();
#endif
        if (++session_frames <= 3) {
#ifdef MSP2807_HOME_ANIMATION
            ESP_LOGI(TAG, "HOME FRAME 320x240 scene=%u frame=%u scene_ms=%llu GPIO4=%d write_hz=%d interval_us=%u write_us=%u clock=%s",
                     animation_scene, session_frames, (unsigned long long)(animation_elapsed_us / 1000),
                     gpio_get_level(EXT_BL), HOME_WRITE_HZ,
                     frame_interval_us(), write_us, home_clock.valid ? "JST" : "unset");
#else
            const unsigned height = (LCD_H + sample_step - 1) / sample_step;
            const unsigned samples = sample_width * height;
            unsigned nonblack = 0;
            for (unsigned i = 0; i < samples; ++i) nonblack += snapshot[i] != 0;
            ESP_LOGI(TAG, "HOME FRAME 320x180 at y=30; MADCTL=0xe8, frame=%u RGB565 nonblack=%u/%u GPIO4=%d write_hz=%d interval_us=%u write_us=%u",
                     session_frames, nonblack, samples, gpio_get_level(EXT_BL), HOME_WRITE_HZ,
                     frame_interval_us(), write_us);
#endif
        }
    } else {
        ESP_LOGW(TAG, "HOME SPI error: %s", esp_err_to_name(err));
    }
}

static void writer_task(void *unused)
{
    (void)unused;
#ifdef MSP2807_HOME_ANIMATION
    int64_t next_due = 0;
    for (;;) {
        if (!atomic_load(&animation_active)) {
            next_due = 0;
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        const int64_t now = esp_timer_get_time();
        const int64_t wait_us = next_due - now;
        if (wait_us > 0) {
            const TickType_t delay = pdMS_TO_TICKS((wait_us + 999) / 1000);
            ulTaskNotifyTake(pdTRUE, delay ? delay : 1);
            continue;
        }
        xSemaphoreTake(available, portMAX_DELAY);
        if (atomic_load(&animation_active)) {
#ifdef MSP2807_HOME_RATE_LAB
            atomic_fetch_add(&home_slots, 1);
#endif
            next_due = esp_timer_get_time() + frame_interval_us();
            render_home_frame();
        }
        xSemaphoreGive(available);
    }
#else
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        render_home_frame();
        xSemaphoreGive(available);
    }
#endif
}

void msp2807_home_init(void)
{
    gpio_set_level(EXT_BL, 0);
    gpio_set_level(SD_CS, 1);
    esp_err_t err = gpio_set_direction(SD_CS, GPIO_MODE_OUTPUT);
    if (err == ESP_OK) err = configure_pins();
    if (err == ESP_OK) err = board_spi3_acquire();

    spi_device_handle_t panel = NULL;
    if (err == ESP_OK) err = add_panel(&panel, PANEL_INIT_HZ);
    if (err == ESP_OK) err = spi_device_acquire_bus(panel, portMAX_DELAY);
    if (err == ESP_OK) {
        err = init_panel(panel);
        spi_device_release_bus(panel);
    }
    if (panel) {
        esp_err_t remove_err = spi_bus_remove_device(panel);
        if (err == ESP_OK) err = remove_err;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HOME LCD init failed: %s", esp_err_to_name(err));
        return;
    }

    available = xSemaphoreCreateBinary();
#ifdef MSP2807_HOME_ANIMATION
    garden_init();
#endif
    if (available && xTaskCreate(writer_task, "msp2807", 3072, NULL, 3, &writer) == pdPASS) {
        xSemaphoreGive(available);
    } else {
        if (available) vSemaphoreDelete(available);
        available = NULL;
        writer = NULL;
        ESP_LOGW(TAG, "HOME LCD task allocation failed");
    }
}

#ifdef MSP2807_HOME_ANIMATION
void msp2807_home_resume(msp2807_scene scene, int tilt_x)
{
    atomic_store(&requested_tilt_x, tilt_x);
    atomic_store(&requested_scene, scene);
    if (writer && !atomic_exchange(&animation_active, true)) xTaskNotifyGive(writer);
}
#else
/* Prefer the native scene size when there is room. RGB565 samples let a
 * busy scene use a coherent, smaller snapshot with the same colors and timing. */
static bool allocate_snapshot(void)
{
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const size_t reserve = 32 * 1024;
    const size_t available_bytes = heap_caps_get_free_size(caps);
    for (int step = 1; step <= 4; step *= 2) {
        const int width = (LCD_W + step - 1) / step;
        const int height = (LCD_H + step - 1) / step;
        const size_t bytes = (size_t)width * height * sizeof(*snapshot);
        if (step != 4 && available_bytes < bytes + reserve) continue;
        snapshot = heap_caps_malloc(bytes, caps);
        if (snapshot) {
            sample_step = step;
            sample_width = width;
            ESP_LOGI(TAG, "HOME snapshot %dx%d (%u bytes)", width, height, (unsigned)bytes);
            return true;
        }
    }
    ESP_LOGW(TAG, "HOME snapshot allocation failed: free=%u largest=%u",
             (unsigned)available_bytes,
             (unsigned)heap_caps_get_largest_free_block(caps));
    return false;
}

bool msp2807_home_begin(int64_t now_us)
{
#ifdef MSP2807_HOME_RATE_LAB
    if (!writer) return false;
    atomic_fetch_add(&home_slots, 1);
    if (now_us < next_frame_us) {
        atomic_fetch_add(&home_timer_skips, 1);
        return false;
    }
    if (xSemaphoreTake(available, 0) != pdTRUE) {
        atomic_fetch_add(&home_writer_skips, 1);
        return false;
    }
#else
    if (!writer || now_us < next_frame_us || xSemaphoreTake(available, 0) != pdTRUE) {
        return false;
    }
#endif
    if (!snapshot && !allocate_snapshot()) {
        next_frame_us = now_us + MEMORY_RETRY_US;
        xSemaphoreGive(available);
        return false;
    }
    next_frame_us = now_us + frame_interval_us();
    return true;
}

void msp2807_home_copy(int y, int rows, const uint16_t *pixels)
{
    if (sample_step == 1) {
        memcpy(snapshot + y * LCD_W, pixels, rows * LCD_W * sizeof(*snapshot));
        return;
    }
    for (int row = 0; row < rows; ++row) {
        const int src_y = y + row;
        if (src_y % sample_step) continue;
        uint16_t *dest = snapshot + src_y / sample_step * sample_width;
        const uint16_t *src = pixels + row * LCD_W;
        for (int x = 0; x < sample_width; ++x) dest[x] = src[x * sample_step];
    }
}

void msp2807_home_submit(void)
{
    xTaskNotifyGive(writer);
}
#endif

void msp2807_home_pause(void)
{
#ifdef MSP2807_HOME_ANIMATION
    if (!writer || !atomic_exchange(&animation_active, false)) return;
    xTaskNotifyGive(writer);
    xSemaphoreTake(available, portMAX_DELAY);
    animation_last_us = 0;
#else
    if (!snapshot) return;
    xSemaphoreTake(available, portMAX_DELAY);
    heap_caps_free(snapshot);
    snapshot = NULL;
    next_frame_us = 0;
#endif
    needs_full_frame = true;
    ESP_LOGI(TAG, "HOME PAUSE frames=%u", session_frames);
    session_frames = 0;
    xSemaphoreGive(available);
}

#ifdef MSP2807_LAB
#include "msp2807_lab.inc"
#include "msp2807_clock.inc"
#include "msp2807_picture.inc"
#include "msp2807_split.inc"
#include "msp2807_signal.inc"
#endif

#ifdef MSP2807_HOME_RATE_LAB
#include "msp2807_home_rate.inc"
#endif
