#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "epub_css.h"
#include "epub_raster.h"

typedef struct epub epub_t;

typedef enum {
    EPUB_OK, EPUB_BAD, EPUB_UNSUPPORTED, EPUB_MEMORY, EPUB_IO
} epub_result_t;

enum { EPUB_MEMBER_PATH_MAX = 320, EPUB_IMAGE = 0x110000 };

// The caller owns the open, seekable file throughout the reader's lifetime.
epub_t *epub_open(FILE *file, epub_result_t *result);
void epub_close(epub_t *book);
const char *epub_title(const epub_t *book);
unsigned epub_chapter_count(const epub_t *book);
epub_result_t epub_seek_chapter(epub_t *book, unsigned chapter);
// Returns a Unicode scalar, EPUB_IMAGE for a local image, or zero at EOF.
// The optional output distinguishes literal code whitespace from prose.
uint32_t epub_next(epub_t *book, bool *literal);
epub_text_layout_t epub_text_layout(const epub_t *book);
// Valid after epub_next returns EPUB_IMAGE, until the next call.
const char *epub_image_path(const epub_t *book);
// Read the intrinsic dimensions and decoder format without decoding pixels.
epub_result_t epub_image_info(epub_t *book, const char *path, unsigned *width,
                              unsigned *height, epub_raster_t *format);
epub_result_t epub_image_dimensions(epub_t *book, const char *path,
                                     unsigned *width, unsigned *height);
bool epub_in_caption(const epub_t *book);
// Visit the current figcaption without consuming its text. Return false to stop early.
typedef bool (*epub_caption_fn)(void *context, uint32_t scalar);
void epub_visit_caption(epub_t *book, uint32_t first, epub_caption_fn visit, void *context);
// Briefly reuse the chapter's ZIP stream to decode an image preview.
// Check epub_result() for any failure restoring the chapter on return.
epub_result_t epub_preview_image(epub_t *book, const char *path, pjpg_tile_fn tile,
                                 void *output, pjpg_info *info, epub_raster_t *format);
// Decode a full baseline JPEG while holding exclusive use of the chapter stream.
typedef bool (*epub_image_continue_fn)(void *context);
epub_result_t epub_read_jpeg_page(epub_t *book, const char *path, epub_raster_t format,
                                  pjpg_crop image, pjpg_tile_fn tile,
                                  epub_image_continue_fn keep_reading, void *output);
// Copy a bounded image member to a seekable staging file for the native crop.
epub_result_t epub_stage_image(epub_t *book, const char *path, int staging_fd,
                              uint32_t limit, uint32_t *length);
epub_result_t epub_result(const epub_t *book);
unsigned epub_encode(uint32_t cp, char out[4]);
