#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "pjpg_preview.h"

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
// Returns a Unicode scalar, EPUB_IMAGE for a local JPEG, or zero at EOF.
// The optional output distinguishes literal code whitespace from prose.
uint32_t epub_next(epub_t *book, bool *literal);
// Valid after epub_next returns EPUB_IMAGE, until the next call.
const char *epub_image_path(const epub_t *book);
// Briefly reuse the chapter's ZIP stream to decode the first JPEG scan.
// Check epub_result() for any failure restoring the chapter on return.
epub_result_t epub_preview_jpeg(epub_t *book, const char *path, pjpg_tile_fn tile,
                                void *output, pjpg_info *info);
// Copy a bounded JPEG member to a seekable staging file for the native crop.
epub_result_t epub_stage_jpeg(epub_t *book, const char *path, int staging_fd,
                              uint32_t limit, uint32_t *length);
epub_result_t epub_result(const epub_t *book);
unsigned epub_encode(uint32_t cp, char out[4]);
