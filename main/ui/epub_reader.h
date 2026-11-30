#pragma once

#include "keymap.h"

typedef enum {
    EPUB_IMAGE_FULL_PAGE,
    EPUB_IMAGE_FIT_WIDTH,
    EPUB_IMAGE_FIXED_SCALE,
    EPUB_IMAGE_VIEW_COUNT
} epub_image_view_t;

enum { EPUB_IMAGE_SCALE_COUNT = 6 };
typedef struct {
    const char *label;
    unsigned percent;
} epub_image_scale_t;

extern const epub_image_scale_t epub_image_scales[EPUB_IMAGE_SCALE_COUNT];
extern const char *const epub_image_views[EPUB_IMAGE_VIEW_COUNT];
unsigned epub_reader_image_view(void);
void epub_reader_set_image_view(unsigned value);
unsigned epub_reader_image_scale(void);
void epub_reader_set_image_scale(unsigned value);

void epub_reader_open(void);
void epub_reader_close(void);
bool epub_reader_key(const keystroke_t *key);
bool epub_reader_dirty(void);
void epub_reader_draw(void);
