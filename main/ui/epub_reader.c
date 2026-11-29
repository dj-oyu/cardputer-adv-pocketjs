#include "epub_reader.h"
#include "epub.h"
#include "jpfont.h"
#include "msp2807.h"
#include "paint.h"
#include "pickmodal.h"
#include "rgb565_fill.h"
#include "sd_media.h"
#include "utf8.h"
#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

enum {
    BOOK_ROWS = 15, LINE_BYTES = 112, LINE_HEIGHT = 14,
    PAGE_TOP = 19, PAGE_LEFT = 13, PAGE_COLS_WIDE = 294, PAGE_COLS_SMALL = 214,
    CODE_LEFT = 6, CODE_TAB = 4,
    PICTURE_MAX_W = 160, PICTURE_MAX_H_WIDE = 120, PICTURE_MAX_H_SMALL = 100
};

typedef struct {
    uint32_t key, size, chapter, offset;
} bookmark_t;

static struct {
    pickmodal_t picker;
    char dir[SD_FSPATH_MAX], filename[sizeof(((struct dirent *)0)->d_name)];
    char lines[BOOK_ROWS][LINE_BYTES];
    char carry[LINE_BYTES];
    struct {
        char path[EPUB_MEMBER_PATH_MAX];
        uint16_t *pixels;
        unsigned width, height;
        epub_result_t error;
        bool attempted;
    } picture;
    FILE *file;
    epub_t *book;
    bookmark_t mark;
    uint32_t generation, offset, next, previous;
    unsigned page;
    unsigned lines_used;
    unsigned code_x;
    size_t carry_len;
    int carry_width;
    uint16_t code_rows, wrapped_rows;
    const char *notice;
    epub_result_t problem;
    bool wide, literal, dirty, external_dirty;
} reader;

static const char *const TAG = "epub";

typedef struct {
    uint16_t cp;
    uint8_t advance;
    uint16_t rows[10];
} epub_glyph_t;

// EPUB punctuation and spacing absent from the card's installed reading face.
// Rows are left-aligned, like the JPF1 bitmaps. Spacing has an empty bitmap.
static const epub_glyph_t supplement[] = {
    {0x00a9, 11, {0x3e00, 0x6300, 0xdd80, 0xd180, 0xd180, 0xdd80, 0x6300, 0x3e00}}, // Copyright sign
    {0x2009, 3, {0}}, // Thin space
    {0x200b, 0, {0}}, // Zero-width space
    {0x2013, 7, {0x0000, 0x0000, 0x0000, 0x0000, 0xfc00}}, // En dash
    {0x2014, 12, {0x0000, 0x0000, 0x0000, 0x0000, 0xffe0}}, // Em dash
    {0x2122, 12, {0xfa20, 0x2360, 0x22a0, 0x2220, 0x2220}}, // Trade mark sign
    {0x25c9, 12, {0x1e00, 0x6180, 0x4080, 0x8c40, 0x9e40, 0x9e40, 0x8c40, 0x4080, 0x6180, 0x1e00}}, // Fisheye
    {0x27a5, 11, {0xc000, 0xc000, 0xc200, 0xc300, 0xc380, 0x7fc0, 0x3f80, 0x0300, 0x0200}}, // Curved-right arrow
    {0xff5e, 12, {0x0000, 0x0000, 0x0000, 0x0000, 0x3880, 0x4700}}, // Fullwidth tilde
};

static const epub_glyph_t *extra_glyph(uint32_t cp) {
    if (cp < 0xa9) return NULL;
    for (unsigned i = 0; i < sizeof(supplement) / sizeof(supplement[0]); i++)
        if (supplement[i].cp == cp && !jpfont_has(JPFONT_TEXT, cp))
            return &supplement[i];
    return NULL;
}

static bool external_ready(void) {
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    return msp2807_surface_ready();
#else
    return false;
#endif
}

static bool is_book(const char *name, size_t n) {
    return n > 5 && strcasecmp(name + n - 5, ".epub") == 0;
}

static void mark_dirty(void) {
    reader.dirty = reader.external_dirty = true;
}

static void sd_failure(void) {
    sd_media_note_error(ESP_ERR_TIMEOUT);
    reader.notice = "SD read failed - Enter to retry";
    mark_dirty();
}

static bool join_path(char out[SD_FSPATH_MAX], const char *name) {
    int n = snprintf(out, SD_FSPATH_MAX, "%s/%s", reader.dir, name);
    return n > 0 && n < SD_FSPATH_MAX;
}

static unsigned scan(unsigned from, pick_row_t *out, unsigned max, bool *more, char *selected) {
    *more = false;
    if (sd_media()->state != SD_MEDIA_READY) return 0;
    DIR *dir = opendir(reader.dir);
    if (!dir) {
        if (errno == EIO || errno == ENODEV) sd_failure();
        return 0;
    }
    unsigned count = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno == EIO || errno == ENODEV) sd_failure();
            break;
        }
        const char *name = entry->d_name;
        if (*name == '.') continue;
        size_t n = strlen(name);
        bool folder = entry->d_type == DT_DIR;
        if (entry->d_type != DT_UNKNOWN && !folder && !is_book(name, n)) continue;
        char path[SD_FSPATH_MAX];
        if (!join_path(path, name)) continue;
        struct stat info;
        bool known = false;
        if (entry->d_type == DT_UNKNOWN) {
            known = stat(path, &info) == 0;
            if (!known) continue;
            folder = S_ISDIR(info.st_mode);
            if (!folder && !is_book(name, n)) continue;
        }
        if (from) {
            from--;
            continue;
        }
        if (count == max) {
            *more = true;
            break;
        }
        if (selected) memcpy(selected, name, n + 1);
        const size_t cap = sizeof(out[count].name) - 1;
        size_t show = n < cap ? n : cap;
        while (show && utf8_is_cont(name[show])) show--;
        memcpy(out[count].name, name, show);
        out[count].name[show] = 0;
        out[count].is_dir = folder;
        if (!folder && !known) known = stat(path, &info) == 0;
        out[count].size = known && info.st_size > 0 ? (uint32_t)info.st_size : 0;
        count++;
        if (selected) break;
    }
    closedir(dir);
    return count;
}

static unsigned fill(void *user, unsigned from, pick_row_t *out, unsigned max, bool *more) {
    (void)user;
    return scan(from, out, max, more, NULL);
}

static void library(void) {
    reader.notice = NULL;
    if (!sd_media_mount()) {
        reader.notice = "Insert SD card and press Enter";
        strcpy(reader.dir, SD_MOUNT_POINT);
    }
    pickmodal_cfg_t config = {
        .title = "EPUB LIBRARY", .hint_rows = "UP/DOWN  ENTER OPEN  ESC BACK",
        .hint_empty = "ENTER REFRESH   ESC BACK",
        .empty = reader.notice ? reader.notice : "No EPUBs or folders here",
        .fill = fill
    };
    pickmodal_open(&reader.picker, &config);
    if (reader.notice) reader.picker.cfg.empty = reader.notice;
    mark_dirty();
    ESP_LOGI(TAG, "LIBRARY ready=%d rows=%u", sd_media()->state == SD_MEDIA_READY,
             reader.picker.count);
}

static const char *message(epub_result_t why) {
    switch (why) {
        case EPUB_UNSUPPORTED: return "Unsupported EPUB or chapter";
        case EPUB_MEMORY: return "Not enough free memory";
        case EPUB_IO: return "SD read failed";
        case EPUB_BAD: return "Cannot read this EPUB";
        default: return "No readable text in this chapter";
    }
}

static void clear_picture(void) {
    free(reader.picture.pixels);
    memset(&reader.picture, 0, sizeof(reader.picture));
}

static void release_book(void) {
    clear_picture();
    epub_close(reader.book);
    reader.book = NULL;
    if (reader.file && sd_media_file_close_safe(reader.generation)) fclose(reader.file);
    reader.file = NULL;
}

static void save_bookmark(void) {
    if (!reader.book || reader.problem != EPUB_OK) return;
    nvs_handle_t handle;
    if (nvs_open("epub", NVS_READWRITE, &handle) != ESP_OK) return;
    if (nvs_set_blob(handle, "position", &reader.mark, sizeof(reader.mark)) == ESP_OK)
        nvs_commit(handle);
    nvs_close(handle);
}

static bookmark_t load_bookmark(void) {
    bookmark_t saved = {0};
    nvs_handle_t handle;
    if (nvs_open("epub", NVS_READONLY, &handle) != ESP_OK) return saved;
    size_t size = sizeof(saved);
    if (nvs_get_blob(handle, "position", &saved, &size) != ESP_OK || size != sizeof(saved))
        saved = (bookmark_t){0};
    nvs_close(handle);
    return saved;
}

static void consume(void) {
    reader.offset++;
    reader.next = epub_next(reader.book, &reader.literal);
}

static int glyph_width(uint32_t cp, const char encoded[4], unsigned size) {
    const epub_glyph_t *extra = extra_glyph(cp);
    if (extra) return extra->advance;
    if (!jpfont_ready(JPFONT_TEXT)) return 6;
    size_t advance;
    return (int)jpfont_advance(JPFONT_TEXT, encoded, size, 0, &advance);
}

static uint32_t position(void) {
    // The overflow fragment is ASCII, so each saved byte is one scalar.
    return reader.offset - reader.carry_len;
}

static void compose_page(void) {
    clear_picture();
    reader.mark.offset = position();
    reader.lines_used = 0;
    reader.code_rows = reader.wrapped_rows = 0;
    const unsigned rows = reader.wide ? BOOK_ROWS : 7;
    const int width = reader.wide ? PAGE_COLS_WIDE : PAGE_COLS_SMALL;
    for (unsigned row = 0; row < rows && (reader.next || reader.carry_len); row++) {
        char *line = reader.lines[row];
        size_t len = reader.carry_len, gap = 0;
        int x = len ? reader.carry_width : 0, gap_x = 0;
        if (len) memcpy(line, reader.carry, len);
        else while (!reader.literal && (reader.next == ' ' || reader.next == '\n')) consume();
        if (reader.next == EPUB_IMAGE && !len) {
            if (!reader.lines_used) {
                strcpy(reader.picture.path, epub_image_path(reader.book));
                consume();
            }
            break;
        }
        const bool code = reader.literal;
        const int available = width - (code ? CODE_LEFT : 0);
        if (code) {
            reader.code_rows |= 1u << row;
            if (reader.code_x) reader.wrapped_rows |= 1u << row;
        } else reader.code_x = 0;
        reader.carry_len = 0;
        while (reader.next && reader.next != '\n' && reader.next != EPUB_IMAGE &&
               reader.literal == code) {
            char encoded[4];
            unsigned size;
            int glyph;
            if (reader.next == '\t') {
                size = CODE_TAB - reader.code_x / 6 % CODE_TAB;
                memset(encoded, ' ', size);
                glyph = 6 * (int)size;
            } else {
                size = epub_encode(reader.next, encoded);
                glyph = glyph_width(reader.next, encoded, size);
            }
            if (len + size >= LINE_BYTES || x + glyph > available) {
                if (!code && gap && reader.next > ' ' && reader.next < 0x7f) {
                    reader.carry_len = len - gap;
                    reader.carry_width = x - gap_x;
                    memcpy(reader.carry, line + gap, reader.carry_len);
                    len = gap - 1;
                }
                break;
            }
            memcpy(line + len, encoded, size);
            len += size;
            x += glyph;
            if (code) reader.code_x += glyph;
            else if (reader.next == ' ') {
                gap = len;
                gap_x = x;
            } else if (size != 1) gap = 0;
            consume();
        }
        if (reader.next == '\n') {
            reader.code_x = 0;
            consume();
        }
        while (!code && len && line[len - 1] == ' ') len--;
        line[len] = 0;
        if (len || code) reader.lines_used = row + 1;
    }
    reader.problem = epub_result(reader.book);
    mark_dirty();
}

static bool more_text(void) {
    return reader.next || reader.carry_len;
}

static bool reset_chapter(unsigned chapter) {
    clear_picture();
    reader.mark.chapter = chapter;
    reader.mark.offset = 0;
    reader.offset = reader.page = reader.lines_used = 0;
    reader.previous = reader.next = 0;
    reader.carry_len = 0;
    reader.code_x = 0;
    reader.literal = false;
    if (!sd_generation_valid(sd_media(), reader.generation)) {
        reader.problem = EPUB_IO;
        return false;
    }
    reader.problem = epub_seek_chapter(reader.book, chapter);
    if (reader.problem != EPUB_OK) return false;
    reader.next = epub_next(reader.book, &reader.literal);
    return true;
}

static void announce_page(void) {
    ESP_LOGI(TAG, "PAGE chapter=%u page=%u offset=%lu lines=%u wide=%d result=%d",
             (unsigned)reader.mark.chapter + 1, reader.page + 1, (unsigned long)reader.mark.offset,
             reader.lines_used, reader.wide, reader.problem);
}

static void present_chapter(unsigned chapter, uint32_t target) {
    if (reset_chapter(chapter)) {
        compose_page();
        while (more_text() && position() <= target && reader.problem == EPUB_OK) {
            reader.previous = reader.mark.offset;
            reader.page++;
            compose_page();
            if ((reader.page & 15) == 0) vTaskDelay(1);
        }
    }
    if (reader.problem == EPUB_IO) {
        release_book();
        sd_failure();
    }
    mark_dirty();
}

static void present_readable(int chapter, int direction, uint32_t target) {
    unsigned count = epub_chapter_count(reader.book);
    bookmark_t before = reader.mark;
    bool had_content = reader.problem == EPUB_OK &&
                       (reader.lines_used || reader.picture.path[0]);
    do {
        present_chapter((unsigned)chapter, target);
        chapter += direction;
    } while (reader.book && reader.problem == EPUB_OK &&
             !reader.lines_used && !reader.picture.path[0] &&
             chapter >= 0 && (unsigned)chapter < count);
    if (had_content && reader.book && reader.problem == EPUB_OK &&
        !reader.lines_used && !reader.picture.path[0])
        present_chapter(before.chapter, before.offset);
    announce_page();
}

static void open_selection(void) {
    bool more;
    pick_row_t row;
    const pick_row_t *visible = pickmodal_current(&reader.picker);
    if (!visible || !scan(reader.picker.cursor, &row, 1, &more, reader.filename) ||
        row.is_dir != visible->is_dir || strcmp(row.name, visible->name)) {
        library();
        return;
    }
    char path[SD_FSPATH_MAX];
    if (!join_path(path, reader.filename)) return;
    if (row.is_dir) {
        strcpy(reader.dir, path);
        library();
        return;
    }
    reader.notice = NULL;
    reader.generation = sd_media()->generation;
    reader.file = fopen(path, "rb");
    if (!reader.file) {
        if (errno == EIO || errno == ENODEV) sd_failure();
        else reader.notice = "Cannot open this file";
        return;
    }
    reader.book = epub_open(reader.file, &reader.problem);
    if (!reader.book) {
        release_book();
        if (reader.problem == EPUB_IO) sd_failure();
        else reader.notice = message(reader.problem);
        ESP_LOGW(TAG, "OPEN result=%d", reader.problem);
        return;
    }

    struct stat info;
    uint32_t key = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        key = (key ^ *p) * 16777619u;
    uint32_t size = fstat(fileno(reader.file), &info) == 0 ? (uint32_t)info.st_size : 0;
    bookmark_t saved = load_bookmark();
    reader.mark = (bookmark_t){.key = key, .size = size};
    reader.lines_used = 0;
    bool resume = saved.key == key && saved.size == size &&
                  saved.chapter < epub_chapter_count(reader.book);
    reader.wide = external_ready();
    ESP_LOGI(TAG, "OPEN chapters=%u", epub_chapter_count(reader.book));
    present_readable(resume ? (int)saved.chapter : 0, 1, resume ? saved.offset : 0);
}

void epub_reader_open(void) {
    reader.wide = external_ready();
    strcpy(reader.dir, SD_MOUNT_POINT);
    library();
}

void epub_reader_close(void) {
    save_bookmark();
    release_book();
}

static bool library_key(const keystroke_t *key) {
    if (key->nav == KEY_BACK) {
        char *slash = strrchr(reader.dir, '/');
        if (slash == reader.dir) return false;
        *slash = 0;
        library();
    } else if (key->nav == KEY_ENTER) {
        if (sd_media()->state != SD_MEDIA_READY || !pickmodal_current(&reader.picker)) library();
        else open_selection();
        mark_dirty();
    } else {
        pickmodal_key(&reader.picker, key);
    }
    return true;
}

bool epub_reader_key(const keystroke_t *key) {
    if (!reader.book) return library_key(key);
    unsigned chapter = reader.mark.chapter;
    switch (key->nav) {
        case KEY_BACK:
            epub_reader_close();
            library();
            break;
        case KEY_ENTER:
            if (external_ready()) {
                reader.wide = !reader.wide;
                present_chapter(chapter, reader.mark.offset);
                announce_page();
            }
            break;
        case KEY_RIGHT:
            if (more_text() && reader.problem == EPUB_OK) {
                reader.previous = reader.mark.offset;
                reader.page++;
                compose_page();
                if (reader.problem == EPUB_IO) {
                    release_book();
                    sd_failure();
                }
                announce_page();
            } else if (chapter + 1 < epub_chapter_count(reader.book)) {
                present_readable((int)chapter + 1, 1, 0);
            }
            break;
        case KEY_LEFT:
            if (reader.page) {
                present_chapter(chapter, reader.previous);
                announce_page();
            } else if (chapter) present_readable((int)chapter - 1, -1, UINT32_MAX);
            break;
        case KEY_UP:
            if (chapter) present_readable((int)chapter - 1, -1, 0);
            break;
        case KEY_DOWN:
            if (chapter + 1 < epub_chapter_count(reader.book))
                present_readable((int)chapter + 1, 1, 0);
            break;
        default:
            break;
    }
    return true;
}

bool epub_reader_dirty(void) {
    return reader.dirty || (!reader.book && reader.picker.dirty);
}

static int font_run(uint16_t *pixels, int y, int rows, int width, int x, int top,
                    const char *s, size_t len, uint16_t ink) {
    const int right = width - PAGE_LEFT;
    if (jpfont_ready(JPFONT_TEXT)) {
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
        return jpfont_draw_clip_width(JPFONT_TEXT, pixels, y, rows, x, top,
                                      s, len, ink, PAGE_LEFT, right, width);
#else
        return jpfont_draw_clip(JPFONT_TEXT, pixels, y, rows, x, top,
                                s, len, ink, PAGE_LEFT, right);
#endif
    }
    for (size_t i = 0; i < len && x < right;) {
        size_t advance;
        uint32_t cp = utf8_decode(s, len, i, &advance);
        char one[2] = {cp < 0x80 ? (char)cp : '?', 0};
        paint_ascii(x, top + 2, one, ink);
        i += advance;
        x += 6;
    }
    return x;
}

static void text(uint16_t *pixels, int y, int rows, int width, int x, int top,
                 const char *s, uint16_t ink) {
    int cell_height = jpfont_cell_h(JPFONT_TEXT);
    if (cell_height < 10) cell_height = 10; // Supplemental glyphs reach ten rows.
    if (top >= y + rows || top + cell_height <= y) return;
    size_t len = strlen(s), start = 0;
    for (size_t i = 0; i < len && x < width - PAGE_LEFT;) {
        size_t advance;
        uint32_t cp = utf8_decode(s, len, i, &advance);
        const epub_glyph_t *extra = extra_glyph(cp);
        if (extra) {
            if (i > start) x = font_run(pixels, y, rows, width, x, top, s + start, i - start, ink);
            for (unsigned gy = 0; gy < sizeof(extra->rows) / sizeof(extra->rows[0]); gy++) {
                if (top + (int)gy < y || top + (int)gy >= y + rows) continue;
                for (unsigned gx = 0; gx < extra->advance; gx++)
                    if (extra->rows[gy] & (0x8000u >> gx))
                        paint_fill(x + gx, top + gy, 1, 1, ink);
            }
            x += extra->advance;
            start = i + advance;
        }
        i += advance;
    }
    if (start < len && x < width - PAGE_LEFT)
        font_run(pixels, y, rows, width, x, top, s + start, len - start, ink);
}

static void page_status(int y, int rows, int top, uint16_t color) {
    if (top >= y + rows || top + 7 <= y) return;
    char status[38];
    snprintf(status, sizeof(status), "CH %u/%u     PAGE %u",
             (unsigned)reader.mark.chapter + 1, epub_chapter_count(reader.book), reader.page + 1);
    paint_ascii(PAGE_LEFT, top, status, color);
}

static int picture_tile(void *context, unsigned x, unsigned y, unsigned w, unsigned h,
                         const uint8_t *rgb) {
    const pjpg_info *info = context;
    const unsigned source_w = info->preview_width, source_h = info->preview_height;
    if (!reader.picture.pixels) {
        unsigned width = source_w, height = source_h;
        unsigned max_h = reader.wide ? PICTURE_MAX_H_WIDE : PICTURE_MAX_H_SMALL;
        if (width > PICTURE_MAX_W) {
            height = height * PICTURE_MAX_W / width;
            width = PICTURE_MAX_W;
        }
        if (height > max_h) {
            width = width * max_h / height;
            height = max_h;
        }
        reader.picture.width = width ? width : 1;
        reader.picture.height = height ? height : 1;
        reader.picture.pixels = malloc(reader.picture.width * reader.picture.height *
                                       sizeof(*reader.picture.pixels));
        if (!reader.picture.pixels) return 0;
    }
    const unsigned width = reader.picture.width, height = reader.picture.height;
    // Use the last input pixel in each output interval. Each output coordinate
    // is assigned once, even when the intervals cross MCU boundaries.
    for (unsigned row = y; row < y + h; row++) {
        unsigned ty = row * height / source_h;
        if ((row + 1) * height / source_h == ty) continue;
        for (unsigned col = x; col < x + w; col++) {
            unsigned tx = col * width / source_w;
            if ((col + 1) * width / source_w == tx) continue;
            const uint8_t *p = rgb + 3 * ((row - y) * w + col - x);
            reader.picture.pixels[ty * width + tx] = board_rgb(p[0], p[1], p[2]);
        }
    }
    return 1;
}

static void load_picture(void) {
    if (!reader.book || !reader.picture.path[0] || reader.picture.attempted) return;
    reader.picture.attempted = true;
    pjpg_info info;
    epub_result_t result = epub_preview_jpeg(reader.book, reader.picture.path,
                                            picture_tile, &info, &info);
    if (result != EPUB_OK) {
        free(reader.picture.pixels);
        reader.picture.pixels = NULL;
        reader.picture.error = result;
    }
    reader.problem = epub_result(reader.book);
    if (result == EPUB_IO || reader.problem == EPUB_IO) {
        release_book();
        sd_failure();
    } else if (result == EPUB_OK) {
        ESP_LOGI(TAG, "JPEG_PREVIEW %ux%u from %ux%u", reader.picture.width,
                 reader.picture.height, info.width, info.height);
    }
}

static void draw_picture(uint16_t *pixels, int y, int rows, int width, int bottom,
                          uint16_t ink) {
    if (!reader.picture.pixels) {
        const char *notice = reader.picture.error == EPUB_MEMORY ?
                             "Not enough free memory" : "JPEG preview unavailable";
        paint_ascii(PAGE_LEFT, PAGE_TOP + 4, notice, ink);
        return;
    }
    int picture_w = (int)reader.picture.width, picture_h = (int)reader.picture.height;
    int x = (width - picture_w) / 2;
    int top = PAGE_TOP + (bottom - PAGE_TOP - picture_h) / 2;
    for (int row = 0; row < rows; row++) {
        int source_y = y + row - top;
        if (source_y >= 0 && source_y < picture_h)
            memcpy(pixels + row * width + x, reader.picture.pixels + source_y * picture_w,
                   picture_w * sizeof(*pixels));
    }
}

static void page_strip(uint16_t *pixels, int y, int rows, int width, int height, bool body) {
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    paint_begin_width(pixels, y, rows, width);
#else
    paint_begin(pixels, y, rows);
#endif
    uint16_t paper = board_rgb(242, 234, 213), ink = board_rgb(37, 35, 31),
             muted = board_rgb(92, 78, 60), rule = board_rgb(179, 154, 120);
    const uint16_t code_fill = board_rgb(223, 243, 233),
                   code_rail = board_rgb(154, 202, 188),
                   code_ink = board_rgb(53, 49, 78),
                   code_wrap = board_rgb(103, 78, 145);
    fill565(pixels, width * rows, paper);
    if (!reader.book) {
        paint_ascii(PAGE_LEFT, 18, "EPUB LIBRARY", ink);
        paint_ascii(PAGE_LEFT, 34, "Choose a book on the Cardputer", muted);
        return;
    }
    if (width != LCD_W && !body) {
        paint_ascii(PAGE_LEFT, 18, "EPUB READER", ink);
        paint_ascii(PAGE_LEFT, 34, "Reading on the Cardputer", muted);
        return;
    }
    const char *title = epub_title(reader.book);
    if (!*title) title = reader.filename;
    paint_clip(PAGE_LEFT, width - PAGE_LEFT);
    text(pixels, y, rows, width, PAGE_LEFT, 2, title, muted);
    paint_fill(PAGE_LEFT, 16, width - 2 * PAGE_LEFT, 1, rule);

    if (body) {
        int bottom = height - 13;
        paint_fill(PAGE_LEFT, bottom, width - 2 * PAGE_LEFT, 1, rule);
        page_status(y, rows, bottom + 4, muted);
        if (reader.problem != EPUB_OK)
            paint_ascii(PAGE_LEFT, PAGE_TOP + 4, message(reader.problem), ink);
        else if (reader.picture.path[0])
            draw_picture(pixels, y, rows, width, bottom, ink);
        else if (!reader.lines_used)
            paint_ascii(PAGE_LEFT, PAGE_TOP + 4, message(reader.problem), ink);
        else for (unsigned line = 0; line < reader.lines_used; line++) {
            int top = PAGE_TOP + (int)line * LINE_HEIGHT;
            if (top >= y + rows || top + LINE_HEIGHT <= y) continue;
            bool code = reader.code_rows & (1u << line);
            if (code) {
                int first = top > y ? top - y : 0;
                int end = top + LINE_HEIGHT < y + rows ? top + LINE_HEIGHT - y : rows;
                for (int row = first; row < end; row++) {
                    uint16_t *dst = pixels + row * width + PAGE_LEFT;
                    *dst++ = code_rail;
                    fill565(dst, width - 2 * PAGE_LEFT - 1, code_fill);
                }
                if (reader.wrapped_rows & (1u << line))
                    paint_ascii(PAGE_LEFT + 1, top + 2, ">", code_wrap);
            }
            text(pixels, y, rows, width, PAGE_LEFT + (code ? CODE_LEFT : 0),
                 top, reader.lines[line], code ? code_ink : ink);
        }
    } else {
        page_status(y, rows, 26, ink);
        if (reader.problem != EPUB_OK) paint_ascii(PAGE_LEFT, 41, message(reader.problem), ink);
        paint_ascii(PAGE_LEFT, 65, "LEFT / RIGHT    Page", muted);
        paint_ascii(PAGE_LEFT, 79, "UP / DOWN       Chapter", muted);
        paint_ascii(PAGE_LEFT, 93, "ENTER           Switch display", muted);
        paint_ascii(PAGE_LEFT, 107, "ESC             Library", muted);
    }
}

#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
static void external_strip(uint16_t *pixels, int y, int rows) {
    page_strip(pixels, y, rows, MSP2807_WIDTH, MSP2807_HEIGHT, reader.wide);
}
#endif

void epub_reader_draw(void) {
    load_picture();
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    if (reader.external_dirty && external_ready() &&
        !msp2807_present_bands(MSP2807_ALL_BANDS, external_strip) && reader.book && reader.wide) {
        reader.wide = false;
        present_chapter(reader.mark.chapter, reader.mark.offset);
        load_picture();
    }
#endif
    reader.dirty = reader.external_dirty = false;
    if (!reader.book) {
        reader.picker.cfg.hint_rows = reader.notice ? reader.notice : "UP/DOWN  ENTER OPEN  ESC BACK";
        if (reader.notice) reader.picker.cfg.empty = reader.notice;
        pickmodal_draw(&reader.picker);
        return;
    }
    uint16_t *strip = board_strip();
    for (int y = 0; y < LCD_H; y += STRIP_H) {
        int rows = LCD_H - y < STRIP_H ? LCD_H - y : STRIP_H;
        page_strip(strip, y, rows, LCD_W, LCD_H, !reader.wide);
        ESP_ERROR_CHECK(board_present(y, rows, strip));
    }
}
