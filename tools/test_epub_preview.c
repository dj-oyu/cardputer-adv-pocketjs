// Compare a chapter stream interrupted by previews with an uninterrupted stream.
#include "epub.h"
#include <stdio.h>
#include <string.h>

static int tile(void *context, unsigned x, unsigned y, unsigned w, unsigned h,
                const uint8_t *rgb) {
    (void)x;
    (void)y;
    (void)rgb;
    unsigned *pixels = context;
    *pixels += w * h;
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    FILE *a = fopen(argv[1], "rb"), *b = fopen(argv[1], "rb");
    if (!a || !b) return 2;
    epub_result_t error;
    epub_t *plain = epub_open(a, &error), *pictures = epub_open(b, &error);
    if (!plain || !pictures || epub_chapter_count(plain) != epub_chapter_count(pictures))
        return 3;
    unsigned decoded = 0, unsupported = 0;
    for (unsigned chapter = 0; chapter < epub_chapter_count(plain); chapter++) {
        if (epub_seek_chapter(plain, chapter) != EPUB_OK ||
            epub_seek_chapter(pictures, chapter) != EPUB_OK) return 3;
        uint32_t queued = 0;
        bool queued_literal = false, has_queued = false;
        for (;;) {
            bool left, right;
            uint32_t expected = epub_next(plain, &left);
            uint32_t actual;
            if (has_queued) {
                actual = queued;
                right = queued_literal;
                has_queued = false;
            } else actual = epub_next(pictures, &right);
            if (actual != expected || left != right) return 4;
            if (!actual) break;
            if (actual != EPUB_IMAGE) continue;
            char path[EPUB_MEMBER_PATH_MAX];
            strcpy(path, epub_image_path(pictures));
            if (strcmp(path, epub_image_path(plain))) return 5;
            // The real pager looks one token past a picture before drawing it.
            queued = epub_next(pictures, &queued_literal);
            has_queued = true;
            pjpg_info info;
            unsigned pixels = 0;
            error = epub_preview_jpeg(pictures, path, tile, &pixels, &info);
            if (epub_result(pictures) != EPUB_OK) return 6;
            if (error == EPUB_UNSUPPORTED) {
                unsupported++;
                continue;
            }
            if (error != EPUB_OK || !info.preview_width || !info.preview_height ||
                pixels != info.preview_width * info.preview_height) return 7;
            decoded++;
        }
        if (epub_result(plain) != EPUB_OK || epub_result(pictures) != EPUB_OK) return 8;
    }
    epub_close(plain);
    epub_close(pictures);
    fclose(a);
    fclose(b);
    printf("Progressive previews %u, unsupported JPEGs %u, text streams identical\n",
           decoded, unsupported);
    return decoded == 0;
}
