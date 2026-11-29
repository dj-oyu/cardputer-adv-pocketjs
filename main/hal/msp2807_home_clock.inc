/* A small right-aligned clock drawn directly into the animation scanline. */
#include <time.h>
#include "../system/sys_clock.h"

enum { CLOCK_COLON = 10, CLOCK_DASH, CLOCK_RIGHT = 304 };
static const uint8_t clock_glyphs[][7] = {
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
    {14,17,17,15,1,1,14}, {0,4,4,0,4,4,0}, {0,0,0,14,0,0,0},
};

static struct {
    int64_t poll_after_us, minute;
    bool valid;
    uint8_t time[5], date[10];
} home_clock = { .minute = -1 };
#ifdef MSP2807_HOME_RATE_LAB
static bool measure_clock = true;
#endif

static void refresh_home_clock(int64_t now_us)
{
    if (now_us < home_clock.poll_after_us) return;
    home_clock.poll_after_us = now_us + 1000000;
    const sys_clock_sample sample = sys_clock_read();
    home_clock.valid = sample.available && sample.trusted;
    if (!home_clock.valid) {
        home_clock.minute = -1;
        return;
    }
    const int64_t minute = sample.seconds / 60;
    if (minute == home_clock.minute) return;
    const time_t jst = sample.seconds + 9 * 60 * 60;
    struct tm local;
    if (!gmtime_r(&jst, &local) || local.tm_year < 100 || local.tm_year > 8099) {
        home_clock.valid = false;
        home_clock.minute = -1;
        return;
    }
    home_clock.minute = minute;
    const unsigned year = local.tm_year + 1900, month = local.tm_mon + 1, day = local.tm_mday;
    const uint8_t time[] = {local.tm_hour / 10, local.tm_hour % 10, CLOCK_COLON,
                            local.tm_min / 10, local.tm_min % 10};
    const uint8_t date[] = {year / 1000, year / 100 % 10, year / 10 % 10, year % 10,
                            CLOCK_DASH, month / 10, month % 10, CLOCK_DASH, day / 10, day % 10};
    memcpy(home_clock.time, time, sizeof(time));
    memcpy(home_clock.date, date, sizeof(date));
}

static void paint_clock_text(int row, unsigned scale, const uint8_t *glyph, unsigned count, uint16_t color)
{
    int x = CLOCK_RIGHT - (count * 6 - 1) * scale;
    for (unsigned i = 0; i < count; ++i, x += 6 * scale) {
        const unsigned bits = clock_glyphs[glyph[i]][row];
        for (unsigned bit = 0; bit < 5; ++bit) {
            if (!(bits & (16u >> bit))) continue;
            for (unsigned col = 0; col < scale; ++col) {
                garden_pixel(x + bit * scale + col, color);
            }
        }
    }
}

static void paint_home_clock(int y)
{
#ifdef MSP2807_HOME_RATE_LAB
    if (!measure_clock) return;
#endif
    if (y >= 18 && y < 39) {
        static const uint8_t unset[] = {CLOCK_DASH, CLOCK_DASH, CLOCK_COLON, CLOCK_DASH, CLOCK_DASH};
        paint_clock_text((y - 18) / 3, 3, home_clock.valid ? home_clock.time : unset,
                         sizeof(unset), garden_rgb(208, 227, 221));
    } else if (home_clock.valid && y >= 46 && y < 60) {
        paint_clock_text((y - 46) / 2, 2, home_clock.date, sizeof(home_clock.date),
                         garden_rgb(147, 178, 172));
    }
}
