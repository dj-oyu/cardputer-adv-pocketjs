#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MSP2807_LEVEL_WAVE,
    MSP2807_OCEAN_STARS,
    MSP2807_SOLAR_SAIL,
    MSP2807_FLOWER,
} msp2807_scene;

#ifdef MSP2807_HOME_DISPLAY
void msp2807_home_init(void);
// Scope a 240x135 foreground frame. Source rectangles use native RGB565,
// with pixels pointing to the first pixel of the rectangle.
bool msp2807_mirror_ready(void);
bool msp2807_mirror_begin(uint32_t generation);
// Use the same foreground transport with native 320x180 source coordinates.
bool msp2807_native_scene_begin(uint32_t generation);
bool msp2807_mirror_full(void);
bool msp2807_mirror_retry_due(void);
void msp2807_mirror_rect(int x, int y, int cols, int rows, const uint16_t *pixels, int stride);
bool msp2807_mirror_end(bool accepted);
#ifdef MSP2807_HOME_ANIMATION
void msp2807_home_resume(msp2807_scene scene, int tilt_x);
enum { MSP2807_WIDTH = 320, MSP2807_HEIGHT = 240, MSP2807_BAND_H = 16,
       MSP2807_BANDS = MSP2807_HEIGHT / MSP2807_BAND_H };
#define MSP2807_ALL_BANDS ((1u << MSP2807_BANDS) - 1u)
typedef void (*msp2807_draw_strip)(uint16_t *pixels, int y, int rows);
bool msp2807_surface_ready(void);
bool msp2807_present_bands(uint32_t bands, msp2807_draw_strip draw);
// Redraw an exact row range on an already initialized surface.
bool msp2807_present_rows(int y, int rows, msp2807_draw_strip draw);
// Replace the wrapped edge in GRAM, then scroll across the full panel width.
bool msp2807_scroll_x(unsigned shift, unsigned x, unsigned y, unsigned width,
                      unsigned height, const uint16_t *pixels);
#else
bool msp2807_home_begin(int64_t now_us);
void msp2807_home_copy(int y, int rows, const uint16_t *pixels);
void msp2807_home_submit(void);
#endif
void msp2807_home_pause(void);
#ifdef MSP2807_HOME_RATE_LAB
void msp2807_home_rate_start(void);
#ifdef MSP2807_HOME_ANIMATION
void msp2807_home_scene_check(void);
#endif
#endif
#ifdef MSP2807_LAB
void msp2807_probe_run(void);
void msp2807_probe_clock(void);
void msp2807_probe_picture(void);
void msp2807_probe_split(void);
void msp2807_probe_signal(bool alternate);
void msp2807_probe_live(bool partial);
#endif
#else
static inline void msp2807_home_init(void) {}
static inline bool msp2807_mirror_ready(void) { return false; }
static inline bool msp2807_mirror_begin(uint32_t generation) { (void)generation; return false; }
static inline bool msp2807_mirror_full(void) { return false; }
static inline bool msp2807_mirror_retry_due(void) { return false; }
static inline void msp2807_mirror_rect(int x, int y, int cols, int rows,
                                      const uint16_t *pixels, int stride)
{
    (void)x; (void)y; (void)cols; (void)rows; (void)pixels; (void)stride;
}
static inline bool msp2807_mirror_end(bool accepted) { (void)accepted; return false; }
static inline bool msp2807_home_begin(int64_t now_us) { (void)now_us; return false; }
static inline void msp2807_home_copy(int y, int rows, const uint16_t *pixels)
{
    (void)y; (void)rows; (void)pixels;
}
static inline void msp2807_home_submit(void) {}
static inline void msp2807_home_pause(void) {}
#endif
