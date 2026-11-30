#include "epub_reader.h"
#include "sdkconfig.h"
#include "epub.h"
#include "jpfont.h"
#include "msp2807.h"
#include "paint.h"
#include "pickmodal.h"
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
#include "pjpg_probe.h"
#endif
#include "rgb565_fill.h"
#include "sd_media.h"
#include "utf8.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    BOOK_ROWS = 15, LINE_BYTES = 112, LINE_HEIGHT = 14,
    PAGE_TOP = 19, PAGE_LEFT = 13, PAGE_COLS_WIDE = 294, PAGE_COLS_SMALL = 214,
    CODE_LEFT = 6, CODE_TAB = 4,
    PICTURE_MAX_W = 160, PICTURE_MAX_H_WIDE = 120, PICTURE_MAX_H_SMALL = 100,
    PICTURE_PAD = 2, PICTURE_MIN_ROWS_WIDE = 4, PICTURE_MIN_ROWS_SMALL = 3
};

#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
enum {
    DETAIL_WIDTH = MSP2807_WIDTH, DETAIL_HEIGHT = MSP2807_HEIGHT,
    DETAIL_STEP = 16, DETAIL_MCU_HEIGHT = 16, DETAIL_FILE_LIMIT = 2 * 1024 * 1024,
    DETAIL_CACHE_COLUMNS = DETAIL_WIDTH / DETAIL_STEP, DETAIL_CACHE_BANDS = MSP2807_BANDS,
    DETAIL_TILE_BYTES = DETAIL_STEP * MSP2807_BAND_H * sizeof(uint16_t),
    DETAIL_PENDING_COLUMNS = 3, DETAIL_MAX_SCROLL_COLUMNS = 3 * DETAIL_STEP,
    DETAIL_NATIVE_ZOOM = 4
};
_Static_assert(DETAIL_WIDTH % DETAIL_STEP == 0 && DETAIL_STEP == (int)MSP2807_BAND_H &&
               DETAIL_TILE_BYTES == 512, "detail scroll tiles must have whole SD sectors");
typedef struct {
    uint16_t *pixels;
    unsigned column, first_band, bands;
} detail_patch_t;

typedef struct {
    unsigned num, den;
} detail_scale_t;

static const unsigned detail_percent[] = {0, 25, 50, 75, 100, 150, 200};
#endif

typedef struct {
    uint32_t key, size, chapter, offset;
} bookmark_t;

typedef struct {
    char path[EPUB_MEMBER_PATH_MAX];
    uint32_t offset;
    unsigned width, height, caption_rows;
} pending_picture_t;

static struct {
    pickmodal_t picker;
    char dir[SD_FSPATH_MAX], filename[sizeof(((struct dirent *)0)->d_name)];
    char lines[BOOK_ROWS][LINE_BYTES];
    char carry[LINE_BYTES];
    pending_picture_t pending_picture;
    struct {
        char path[EPUB_MEMBER_PATH_MAX];
        uint16_t *pixels;
        unsigned width, height, row, rows;
        unsigned frame_width, frame_height, caption_rows;
        bool standalone;
        epub_result_t error;
        epub_raster_t format;
        bool attempted;
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
        unsigned source_width, source_height, x, y, shown_x, shown_y, shift;
        unsigned zoom, shown_zoom;
        int staging_fd;
        pjpg_detail *decoder;
        uint32_t staged_size;
        char temporary[sizeof(SD_MOUNT_POINT "/pj000000.tmp")];
        const char *detail_notice;
        unsigned cache_column, cache_band;
        detail_patch_t patches[DETAIL_PENDING_COLUMNS];
        bool detail, detail_shown, cache_valid;
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
        bool scalar_idct, repeat_detail;
#endif
#endif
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
} reader = {
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    .picture.staging_fd = -1
#else
    0
#endif
};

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

#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
static void detail_drop_cache(void) {
    for (unsigned i = 0; i < DETAIL_PENDING_COLUMNS; i++) {
        free(reader.picture.patches[i].pixels);
        reader.picture.patches[i].pixels = NULL;
    }
    reader.picture.cache_valid = false;
}

static void close_detail_file(void) {
    pjpg_detail_close(reader.picture.decoder);
    reader.picture.decoder = NULL;
    detail_drop_cache();
    if (reader.picture.staging_fd < 0) return;
    if (sd_media_file_close_safe(reader.generation)) {
        close(reader.picture.staging_fd);
        unlink(reader.picture.temporary);
    }
    reader.picture.staging_fd = -1;
    reader.picture.staged_size = 0;
}
#endif

static void clear_picture(void) {
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    close_detail_file();
#endif
    free(reader.picture.pixels);
    memset(&reader.picture, 0, sizeof(reader.picture));
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    reader.picture.staging_fd = -1;
#endif
}

static void release_book(void) {
    clear_picture();
    reader.pending_picture.path[0] = 0;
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
    if (reader.pending_picture.path[0]) return reader.pending_picture.offset;
    // The overflow fragment is ASCII, so each saved byte is one scalar.
    return reader.offset - reader.carry_len;
}

typedef struct {
    unsigned rows, limit, width, used, bytes, gap, gap_width;
} caption_measure_t;

static bool measure_caption_scalar(void *context, uint32_t cp) {
    caption_measure_t *m = context;
    if (!m->bytes && (cp == ' ' || cp == '\n')) return true;
    if (cp == '\n') {
        m->used = m->bytes = m->gap = 0;
        return m->rows < m->limit;
    }
    char encoded[4];
    unsigned size = epub_encode(cp, encoded);
    unsigned glyph = glyph_width(cp, encoded, size);
    if (!m->bytes || m->bytes + size >= LINE_BYTES || m->used + glyph > m->width) {
        if (m->rows == m->limit) return false;
        m->rows++;
        if (m->gap && cp > ' ' && cp < 0x7f) {
            m->bytes -= m->gap;
            m->used -= m->gap_width;
        } else m->used = m->bytes = 0;
        m->gap = 0;
        if (!m->bytes && cp == ' ') return true;
    }
    m->used += glyph;
    m->bytes += size;
    if (cp == ' ') {
        m->gap = m->bytes;
        m->gap_width = m->used;
    } else if (size != 1) m->gap = 0;
    return true;
}

static void queue_picture(unsigned width, unsigned rows) {
    pending_picture_t *p = &reader.pending_picture;
    p->offset = position();
    strcpy(p->path, epub_image_path(reader.book));
    consume();
    while (!reader.literal && (reader.next == ' ' || reader.next == '\n')) consume();
    if (epub_image_dimensions(reader.book, p->path, &p->width, &p->height) != EPUB_OK)
        p->width = p->height = 0;
    caption_measure_t caption = {.limit = rows, .width = width};
    epub_visit_caption(reader.book, reader.next, measure_caption_scalar, &caption);
    p->caption_rows = caption.rows;
}

static void fit_picture(unsigned *w, unsigned *h, unsigned max_w, unsigned max_h) {
    if (*w > max_w) {
        *h = (*h * max_w + *w / 2) / *w;
        *w = max_w;
    }
    if (*h > max_h) {
        *w = (*w * max_h + *h / 2) / *h;
        *h = max_h;
    }
    if (!*w) *w = 1;
    if (!*h) *h = 1;
}

static unsigned place_picture(unsigned row, unsigned rows, unsigned body_width) {
    pending_picture_t *p = &reader.pending_picture;
    const unsigned remaining = rows - row;
    const bool text_after = reader.next && reader.next != EPUB_IMAGE;
    const bool standalone = !row && !text_after;
    unsigned w = p->width, h = p->height;
    if (w && h) fit_picture(&w, &h, body_width, rows * LINE_HEIGHT - 2 * PICTURE_PAD);
    unsigned preferred = h ? (h + 2 * PICTURE_PAD + LINE_HEIGHT - 1) / LINE_HEIGHT :
                             (rows + 1) / 2;
    unsigned minimum = reader.wide ? PICTURE_MIN_ROWS_WIDE : PICTURE_MIN_ROWS_SMALL;
    if (minimum > preferred) minimum = preferred;
    unsigned following = text_after ? (p->caption_rows ? p->caption_rows : 2) : 0;
    // Long captions can continue on the next page. Keep a large image readable.
    unsigned image_share = preferred < rows / 2 ? preferred : rows / 2;
    if (following > rows - image_share) following = rows - image_share;
    if (row && remaining < minimum + following) return 0;
    unsigned allocated = standalone ? rows : remaining - following;
    if (!standalone && allocated > preferred) allocated = preferred;
    if (w && h) fit_picture(&w, &h, body_width, allocated * LINE_HEIGHT - 2 * PICTURE_PAD);
    strcpy(reader.picture.path, p->path);
    p->path[0] = 0;
    reader.picture.row = row;
    reader.picture.rows = allocated;
    reader.picture.frame_width = w;
    reader.picture.frame_height = h;
    reader.picture.caption_rows = p->caption_rows;
    reader.picture.standalone = standalone;
    return allocated;
}

static void compose_page(void) {
    clear_picture();
    reader.mark.offset = position();
    reader.lines_used = 0;
    reader.code_rows = reader.wrapped_rows = 0;
    const unsigned rows = reader.wide ? BOOK_ROWS : 7;
    const int width = reader.wide ? PAGE_COLS_WIDE : PAGE_COLS_SMALL;
    for (unsigned row = 0; row < rows &&
         (reader.next || reader.carry_len || reader.pending_picture.path[0]); row++) {
        char *line = reader.lines[row];
        size_t len = reader.carry_len, gap = 0;
        int x = len ? reader.carry_width : 0, gap_x = 0;
        if (len) memcpy(line, reader.carry, len);
        else if (!reader.pending_picture.path[0])
            while (!reader.literal && (reader.next == ' ' || reader.next == '\n')) consume();
        if (!len && (reader.next == EPUB_IMAGE || reader.pending_picture.path[0])) {
            // The page owns one preview buffer and one target for the detail key.
            if (reader.picture.path[0]) break;
            if (!reader.pending_picture.path[0]) queue_picture(width, rows);
            const unsigned picture_rows = place_picture(row, rows, width);
            if (!picture_rows) break;
            reader.lines_used = row + picture_rows;
            row += picture_rows - 1;
            reader.code_x = 0;
            continue;
        }
        const bool code = reader.literal;
        const bool caption = epub_in_caption(reader.book);
        const int available = width - (code ? CODE_LEFT : 0);
        if (code) {
            reader.code_rows |= 1u << row;
            if (reader.code_x) reader.wrapped_rows |= 1u << row;
        } else reader.code_x = 0;
        reader.carry_len = 0;
        while (reader.next && reader.next != '\n' && reader.next != EPUB_IMAGE &&
               reader.literal == code && epub_in_caption(reader.book) == caption) {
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
    return reader.next || reader.carry_len || reader.pending_picture.path[0];
}

static bool reset_chapter(unsigned chapter) {
    clear_picture();
    reader.pending_picture.path[0] = 0;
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

#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
static detail_scale_t detail_scale(unsigned zoom) {
    if (zoom) return (detail_scale_t){detail_percent[zoom], 100};
    unsigned w = reader.picture.source_width, h = reader.picture.source_height;
    if (w <= DETAIL_WIDTH && h <= DETAIL_HEIGHT) return (detail_scale_t){1, 1};
    if (DETAIL_WIDTH * h <= DETAIL_HEIGHT * w)
        return (detail_scale_t){DETAIL_WIDTH, w};
    return (detail_scale_t){DETAIL_HEIGHT, h};
}

static unsigned detail_source_span(unsigned screen, detail_scale_t scale) {
    return (screen * scale.den + scale.num - 1) / scale.num;
}

static unsigned detail_pan(unsigned pos, unsigned size, unsigned visible, int move) {
    int next = (int)pos + move;
    unsigned limit = size > visible ? size - visible : 0;
    return next <= 0 ? 0 : (unsigned)next > limit ? limit : (unsigned)next;
}

static void detail_change_zoom(int step) {
    int next = (int)reader.picture.zoom + step;
    const detail_scale_t fit = detail_scale(0);
    while (next > 0 && next < DETAIL_NATIVE_ZOOM &&
           detail_percent[next] * fit.den <= 100 * fit.num)
        next += step;
    if (next < 0 || next >= (int)(sizeof(detail_percent) / sizeof(*detail_percent))) return;

    const detail_scale_t before = detail_scale(reader.picture.zoom), after = detail_scale(next);
    unsigned old_w = detail_source_span(DETAIL_WIDTH, before);
    unsigned old_h = detail_source_span(DETAIL_HEIGHT, before);
    unsigned w = detail_source_span(DETAIL_WIDTH, after);
    unsigned h = detail_source_span(DETAIL_HEIGHT, after);
    if (old_w > reader.picture.source_width) old_w = reader.picture.source_width;
    if (old_h > reader.picture.source_height) old_h = reader.picture.source_height;
    reader.picture.x = detail_pan(reader.picture.x, reader.picture.source_width, w,
                                  ((int)old_w - (int)w) / 2);
    reader.picture.y = detail_pan(reader.picture.y, reader.picture.source_height, h,
                                  ((int)old_h - (int)h) / 2);
    reader.picture.zoom = (unsigned)next;
    mark_dirty();
}

static bool detail_key(const keystroke_t *key) {
    bool zoom = key->len == 1 && (key->text[0] == 'z' || key->text[0] == 'Z');
    if (zoom && !reader.picture.detail && reader.wide && external_ready() &&
        reader.picture.source_width) {
        unsigned w = reader.picture.source_width, h = reader.picture.source_height;
        reader.picture.x = w > DETAIL_WIDTH ? (w - DETAIL_WIDTH) / 16 * 8 : 0;
        reader.picture.y = h > DETAIL_HEIGHT ? (h - DETAIL_HEIGHT) / 16 * 8 : 0;
        reader.picture.zoom = DETAIL_NATIVE_ZOOM;
        reader.picture.detail_notice = NULL;
        reader.picture.detail = true;
        reader.picture.detail_shown = false;
        mark_dirty();
        return true;
    }
    if (!reader.picture.detail) return false;
    if (zoom || key->nav == KEY_BACK || key->nav == KEY_ENTER) {
        reader.picture.detail = false;
        detail_drop_cache();
        mark_dirty();
        ESP_LOGI(TAG, "JPEG_OVERVIEW");
        return true;
    }
    if (key->len == 1) {
        const char c = key->text[0];
        if (c == '-' || c == '=' || c == '+') {
            detail_change_zoom(c == '-' ? -1 : 1);
            return true;
        }
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
        if (c == '?' && reader.picture.format == EPUB_RASTER_PROGRESSIVE) {
            reader.picture.scalar_idct = !reader.picture.scalar_idct;
            reader.picture.repeat_detail = true;
            mark_dirty();
            return true;
        }
#endif
    }
    const detail_scale_t scale = detail_scale(reader.picture.zoom);
    const int pan = (int)detail_source_span(DETAIL_STEP, scale);
    unsigned x = reader.picture.x, y = reader.picture.y;
    switch (key->nav) {
        case KEY_LEFT: case KEY_RIGHT:
            x = detail_pan(x, reader.picture.source_width, detail_source_span(DETAIL_WIDTH, scale),
                           key->nav == KEY_RIGHT ? pan : -pan);
            break;
        case KEY_UP: case KEY_DOWN:
            y = detail_pan(y, reader.picture.source_height, detail_source_span(DETAIL_HEIGHT, scale),
                           key->nav == KEY_DOWN ? pan : -pan);
            break;
        default:
            break;
    }
    if (x != reader.picture.x || y != reader.picture.y) {
        reader.picture.x = x;
        reader.picture.y = y;
        mark_dirty();
    }
    return true;
}
#endif

bool epub_reader_key(const keystroke_t *key) {
    if (!reader.book) return library_key(key);
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    if (detail_key(key)) return true;
#endif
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
    epub_result_t result = epub_preview_image(reader.book, reader.picture.path,
                                             picture_tile, &info, &info, &reader.picture.format);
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
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
        reader.picture.source_width = info.width;
        reader.picture.source_height = info.height;
#endif
        const char *kind = reader.picture.format == EPUB_RASTER_PNG ? "PNG" :
                           reader.picture.format == EPUB_RASTER_SVG ? "SVG" : "JPEG";
        ESP_LOGI(TAG, "%s_PREVIEW %ux%u from %ux%u at row=%u rows=%u format=%u", kind,
                 reader.picture.width, reader.picture.height, info.width, info.height,
                 reader.picture.row, reader.picture.rows, (unsigned)reader.picture.format);
        ESP_LOGI(TAG, "IMAGE_LAYOUT %ux%u row=%u rows=%u caption=%u standalone=%d",
                 reader.picture.frame_width, reader.picture.frame_height, reader.picture.row,
                 reader.picture.rows, reader.picture.caption_rows, reader.picture.standalone);
    }
}

static void draw_picture(uint16_t *pixels, int y, int rows, int width, int area_top,
                         int bottom, bool inline_picture, uint16_t ink) {
    if (!reader.picture.pixels) {
        const char *notice = reader.picture.error == EPUB_MEMORY ?
                             "Not enough free memory" : "Image preview unavailable";
        paint_ascii(PAGE_LEFT, area_top + 4, notice, ink);
        return;
    }
    const int source_w = (int)reader.picture.width, source_h = (int)reader.picture.height;
    unsigned frame_w = inline_picture ? reader.picture.frame_width : 0;
    unsigned frame_h = inline_picture ? reader.picture.frame_height : 0;
    if (!frame_w || !frame_h) {
        frame_w = source_w;
        frame_h = source_h;
    }
    fit_picture(&frame_w, &frame_h, width, bottom - area_top);
    const int picture_w = (int)frame_w, picture_h = (int)frame_h;
    const int x = (width - picture_w) / 2;
    const int top = area_top + (bottom - area_top - picture_h) / 2;
    for (int row = 0; row < rows; row++) {
        int py = y + row - top;
        if (py < 0 || py >= picture_h) continue;
        uint16_t *dst = pixels + row * width + x;
        const uint16_t *src = reader.picture.pixels + py * source_h / picture_h * source_w;
        if (picture_w == source_w) memcpy(dst, src, picture_w * sizeof(*dst));
        else for (int col = 0; col < picture_w; col++) dst[col] = src[col * source_w / picture_w];
    }
}

#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
static void draw_detail_overview(uint16_t *pixels, int y, int rows, int width, int height,
                                 uint16_t ink, uint16_t muted) {
    const int top = 1, bottom = height - 13;
    draw_picture(pixels, y, rows, width, top, bottom, false, ink);
    char status[38];
    if (reader.picture.zoom)
        snprintf(status, sizeof(status), "%u%%  -/= ZOOM  ARROWS PAN  Z BACK",
                 detail_percent[reader.picture.zoom]);
    else
        snprintf(status, sizeof(status), "FIT   -/= ZOOM  Z BACK");
    paint_ascii(PAGE_LEFT, height - 9, status, muted);
    if (!reader.picture.pixels || !reader.picture.detail_shown) return;

    const unsigned pw = reader.picture.width, ph = reader.picture.height;
    const unsigned sw = reader.picture.source_width, sh = reader.picture.source_height;
    const unsigned start_x = reader.picture.shown_x, start_y = reader.picture.shown_y;
    const detail_scale_t scale = detail_scale(reader.picture.shown_zoom);
    unsigned end_x = start_x + detail_source_span(DETAIL_WIDTH, scale);
    unsigned end_y = start_y + detail_source_span(DETAIL_HEIGHT, scale);
    if (end_x > sw) end_x = sw;
    if (end_y > sh) end_y = sh;
    const int image_x = (width - (int)pw) / 2;
    const int image_y = top + (bottom - top - (int)ph) / 2;
    const int x0 = image_x + (int)(start_x * pw / sw);
    const int y0 = image_y + (int)(start_y * ph / sh);
    const int x1 = image_x + (int)((end_x * pw + sw - 1) / sw);
    const int y1 = image_y + (int)((end_y * ph + sh - 1) / sh);

    // Draw a light frame with a dark outer edge so it reads over either image tone.
    for (int pad = 1; pad >= 0; pad--) {
        uint16_t color = pad ? board_rgb(57, 37, 19) : board_rgb(255, 222, 121);
        paint_fill(x0 - pad, y0 - pad, x1 - x0 + 2 * pad, 1, color);
        paint_fill(x0 - pad, y1 - 1 + pad, x1 - x0 + 2 * pad, 1, color);
        paint_fill(x0 - pad, y0 - pad, 1, y1 - y0 + 2 * pad, color);
        paint_fill(x1 - 1 + pad, y0 - pad, 1, y1 - y0 + 2 * pad, color);
    }
}
#endif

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
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    if (reader.picture.detail) {
        if (width == LCD_W) draw_detail_overview(pixels, y, rows, width, height, ink, muted);
        return;
    }
#endif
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
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
        if (reader.wide && reader.picture.source_width)
            paint_ascii(width - PAGE_LEFT - 48, bottom + 4, "Z Detail", muted);
#endif
        if (reader.problem != EPUB_OK)
            paint_ascii(PAGE_LEFT, PAGE_TOP + 4, message(reader.problem), ink);
        else if (!reader.lines_used)
            paint_ascii(PAGE_LEFT, PAGE_TOP + 4, message(reader.problem), ink);
        else for (unsigned line = 0; line < reader.lines_used; line++) {
            int top = PAGE_TOP + (int)line * LINE_HEIGHT;
            if (reader.picture.rows && line == reader.picture.row) {
                int picture_bottom = top + (int)reader.picture.rows * LINE_HEIGHT;
                if (top < y + rows && picture_bottom > y)
                    draw_picture(pixels, y, rows, width, top + PICTURE_PAD,
                                 picture_bottom - PICTURE_PAD, true, ink);
                line += reader.picture.rows - 1;
                continue;
            }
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
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
        if (reader.picture.detail_notice) {
            paint_ascii(PAGE_LEFT, 51, reader.picture.detail_notice, muted);
        } else if (reader.picture.source_width)
            paint_ascii(PAGE_LEFT, 51, "Z              Image detail", muted);
#endif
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

static epub_result_t stage_detail(void) {
    if (reader.picture.staging_fd >= 0) return EPUB_OK;
    // Exclusive creation avoids overwriting a file on the user's SD card.
    int fd = -1;
    for (int attempt = 0; attempt < 4 && fd < 0; attempt++) {
        snprintf(reader.picture.temporary, sizeof(reader.picture.temporary),
                 SD_MOUNT_POINT "/pj%06lx.tmp", (unsigned long)(esp_random() & 0xffffffu));
        fd = open(reader.picture.temporary, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0 && errno != EEXIST) return EPUB_IO;
    }
    if (fd < 0) return EPUB_IO;
    reader.picture.staging_fd = fd;
    epub_result_t result = epub_stage_image(reader.book, reader.picture.path, fd,
                                           DETAIL_FILE_LIMIT, &reader.picture.staged_size);
    if (result != EPUB_OK) close_detail_file();
    return result;
}

typedef enum { DETAIL_FULL, DETAIL_COLUMNS, DETAIL_ROWS } detail_draw_t;

typedef struct {
    uint16_t *pixels, *tiles;
    unsigned width, height, band, rows;
    detail_scale_t scale;
    uint32_t hash;
    int64_t last_yield;
    bool spi_error, io_error, edge, seed_cache;
} detail_display_t;

static detail_display_t *detail_display;

static size_t detail_read(void *context, uint32_t offset, uint8_t *out, size_t count) {
    detail_display_t *display = detail_display;
    const int64_t now = esp_timer_get_time();
    if (now - display->last_yield > 25000) {
        vTaskDelay(1);
        display->last_yield = now;
    }
    int fd = *(const int *)context;
    off_t where = lseek(fd, offset, SEEK_SET);
    ssize_t got = where == (off_t)offset ? read(fd, out, count) : -1;
    if (got == (ssize_t)count) return count;
    ESP_LOGW(TAG, "Image cache read offset=%lu bytes=%u got=%ld errno=%d",
             (unsigned long)offset, (unsigned)count, (long)got, errno);
    display->io_error = true;
    return 0;
}

static size_t detail_stream_read(void *context, uint8_t *out, size_t count) {
    uint32_t *offset = context;
    size_t left = reader.picture.staged_size - *offset;
    if (count > left) count = left;
    if (count && out)
        count = detail_read(&reader.picture.staging_fd, *offset, out, count);
    *offset += count;
    return count;
}

static void detail_band_strip(uint16_t *pixels, int y, int rows) {
    const detail_display_t *d = detail_display;
    const int first = (int)d->band * MSP2807_BAND_H;
    const unsigned left = (MSP2807_WIDTH - d->width) / 2;
    for (int row = 0; row < rows; row++) {
        int src = y + row - first;
        uint16_t *dst = pixels + row * MSP2807_WIDTH;
        bool has_pixels = src >= 0 && (unsigned)src < d->rows;
        if (!has_pixels || d->width < MSP2807_WIDTH)
            fill565(dst, MSP2807_WIDTH, board_rgb(242, 234, 213));
        if (has_pixels)
            memcpy(dst + left, d->pixels + src * d->width, d->width * sizeof(*dst));
    }
}

// Store the viewport after the staged JPEG, one sector per 16x16 RGB565 tile.
static bool detail_cache_io(unsigned band, unsigned column, void *pixels,
                            size_t bytes, bool store) {
    const unsigned begin = (reader.picture.staged_size + DETAIL_TILE_BYTES - 1) /
                           DETAIL_TILE_BYTES;
    const off_t offset = (begin + band * DETAIL_CACHE_COLUMNS + column) * DETAIL_TILE_BYTES;
    const int fd = reader.picture.staging_fd;
    if (lseek(fd, offset, SEEK_SET) != offset) return false;
    return (store ? write(fd, pixels, bytes) : read(fd, pixels, bytes)) == (ssize_t)bytes;
}

static bool detail_cache_band(detail_display_t *d, unsigned band, bool store) {
    const size_t bytes = DETAIL_CACHE_COLUMNS * DETAIL_TILE_BYTES;
    if (!store) {
        if (!detail_cache_io(band, 0, d->tiles, bytes, false)) return false;
        const unsigned words = DETAIL_TILE_BYTES / sizeof(uint16_t);
        for (unsigned i = 0; i < DETAIL_PENDING_COLUMNS; i++) {
            const detail_patch_t *patch = &reader.picture.patches[i];
            if (!patch->pixels || !(patch->bands & (1u << band))) continue;
            const unsigned row = (band + DETAIL_CACHE_BANDS - patch->first_band) %
                                 DETAIL_CACHE_BANDS;
            memcpy(d->tiles + patch->column * words, patch->pixels + row * words,
                   DETAIL_TILE_BYTES);
        }
    }
    for (unsigned col = 0; col < DETAIL_CACHE_COLUMNS; col++) {
        unsigned screen_col = (col + DETAIL_CACHE_COLUMNS - reader.picture.cache_column) %
                              DETAIL_CACHE_COLUMNS;
        for (unsigned row = 0; row < MSP2807_BAND_H; row++) {
            uint16_t *screen = d->pixels + row * DETAIL_WIDTH + screen_col * DETAIL_STEP;
            uint16_t *tile = d->tiles + (col * MSP2807_BAND_H + row) * DETAIL_STEP;
            if (store) memcpy(tile, screen, DETAIL_STEP * sizeof(*tile));
            else memcpy(screen, tile, DETAIL_STEP * sizeof(*tile));
        }
    }
    if (!store) return true;
    if (!detail_cache_io(band, 0, d->tiles, bytes, true)) return false;
    for (unsigned i = 0; i < DETAIL_PENDING_COLUMNS; i++) {
        detail_patch_t *patch = &reader.picture.patches[i];
        if (!patch->pixels) continue;
        patch->bands &= ~(1u << band);
        if (!patch->bands) {
            free(patch->pixels);
            patch->pixels = NULL;
        }
    }
    return true;
}

static bool detail_show_band(detail_display_t *d, unsigned rows) {
    d->rows = rows;
    for (unsigned i = 0; i < d->width * rows; i++)
        d->hash = (d->hash ^ d->pixels[i]) * 16777619u;
    d->spi_error = !msp2807_present_bands(1u << d->band, detail_band_strip);
    if (d->seed_cache && !d->spi_error) {
        if (!d->tiles) d->tiles = malloc(DETAIL_CACHE_COLUMNS * DETAIL_TILE_BYTES);
        d->seed_cache = d->tiles && detail_cache_band(d, d->band, true);
    }
    d->band++;
    return !d->spi_error;
}

static bool detail_finish_tiles(detail_display_t *d, unsigned right, unsigned bottom) {
    if (d->edge || right != d->width) return true;
    unsigned filled = bottom - d->band * MSP2807_BAND_H;
    while (filled >= MSP2807_BAND_H) {
        if (!detail_show_band(d, MSP2807_BAND_H)) return false;
        filled -= MSP2807_BAND_H;
        if (filled)
            memmove(d->pixels, d->pixels + MSP2807_BAND_H * d->width,
                    filled * d->width * sizeof(*d->pixels));
    }
    return bottom < d->height || !filled || detail_show_band(d, filled);
}

static int detail_tile(void *context, unsigned x, unsigned y, unsigned w, unsigned h,
                       const uint8_t *rgb) {
    detail_display_t *d = context;
    unsigned partial_y = d->edge ? y : y - d->band * MSP2807_BAND_H;
    for (unsigned row = 0; row < h; row++) {
        uint16_t *dst = d->pixels + (partial_y + row) * d->width + x;
        for (unsigned col = 0; col < w; col++, rgb += 3)
            *dst++ = board_rgb(rgb[0], rgb[1], rgb[2]);
    }
    return detail_finish_tiles(d, x + w, y + h);
}

static unsigned detail_scaled_span(unsigned source, detail_scale_t scale) {
    return (source * scale.num + scale.den - 1) / scale.den;
}

static int detail_scaled_tile(void *context, unsigned x, unsigned y, unsigned w, unsigned h,
                              const uint8_t *rgb) {
    detail_display_t *d = context;
    const detail_scale_t scale = d->scale;
    const unsigned left = detail_scaled_span(x, scale);
    const unsigned top = detail_scaled_span(y, scale);
    unsigned right = detail_scaled_span(x + w, scale);
    unsigned bottom = detail_scaled_span(y + h, scale);
    if (right > d->width) right = d->width;
    if (bottom > d->height) bottom = d->height;
    if (left >= right || top >= bottom) return 1;
    const unsigned first = d->band * MSP2807_BAND_H;
    for (unsigned row = top; row < bottom; row++) {
        const unsigned src_y = row * scale.den / scale.num - y;
        const uint8_t *src = rgb + 3 * src_y * w;
        uint16_t *dst = d->pixels + (row - first) * d->width + left;
        for (unsigned col = left; col < right; col++) {
            const uint8_t *p = src + 3 * (col * scale.den / scale.num - x);
            *dst++ = board_rgb(p[0], p[1], p[2]);
        }
    }
    return detail_finish_tiles(d, right, bottom);
}

static bool can_scroll_detail(int dx) {
    const unsigned width = reader.picture.source_width;
    return reader.picture.detail_shown && reader.picture.shown_y == reader.picture.y &&
           dx && dx > -DETAIL_WIDTH && dx < DETAIL_WIDTH &&
           reader.picture.shown_x + DETAIL_WIDTH <= width &&
           reader.picture.x + DETAIL_WIDTH <= width;
}

static unsigned detail_cache_advance(unsigned now, unsigned size, int step) {
    return (now + size + step / DETAIL_STEP) % size;
}

static bool detail_cache_column(detail_display_t *d, unsigned column, unsigned src) {
    detail_patch_t *slot = NULL;
    for (unsigned i = 0; i < DETAIL_PENDING_COLUMNS; i++) {
        detail_patch_t *patch = &reader.picture.patches[i];
        if (patch->pixels && patch->column == column) {
            slot = patch;
            break;
        }
        if (!slot && !patch->pixels) slot = patch;
    }
    if (!slot) return false;
    if (d->width == DETAIL_STEP) {
        free(slot->pixels);
        slot->pixels = d->pixels;
        d->pixels = NULL;
    } else {
        if (!slot->pixels)
            slot->pixels = malloc(DETAIL_STEP * DETAIL_HEIGHT * sizeof(*slot->pixels));
        if (!slot->pixels) return false;
        for (unsigned y = 0; y < DETAIL_HEIGHT; y++)
            memcpy(slot->pixels + y * DETAIL_STEP, d->pixels + y * d->width + src,
                   DETAIL_STEP * sizeof(*slot->pixels));
    }
    slot->column = column;
    slot->first_band = reader.picture.cache_band;
    slot->bands = (1u << DETAIL_CACHE_BANDS) - 1;
    return true;
}

static void detail_cache_shift_columns(detail_display_t *d, int step) {
    if (step % DETAIL_STEP) {
        detail_drop_cache();
        return;
    }
    unsigned prev = reader.picture.cache_column;
    unsigned next = detail_cache_advance(prev, DETAIL_CACHE_COLUMNS, step);
    unsigned column = step > 0 ? prev : next;
    for (unsigned x = 0; x < d->width; x += DETAIL_STEP) {
        if (!detail_cache_column(d, column, x)) {
            // Keep the LCD scroll fast when the cache cannot hold the new columns.
            detail_drop_cache();
            return;
        }
        column = (column + 1) % DETAIL_CACHE_COLUMNS;
    }
    reader.picture.cache_column = next;
}

static bool detail_cache_shift_rows(detail_display_t *d, int step) {
    const unsigned prev = reader.picture.cache_band;
    const unsigned next = detail_cache_advance(prev, DETAIL_CACHE_BANDS, step);
    if (!detail_cache_band(d, step > 0 ? prev : next, true)) return false;
    for (unsigned y = 0; y < DETAIL_CACHE_BANDS; y++) {
        if (!detail_cache_band(d, (next + y) % DETAIL_CACHE_BANDS, false) ||
            !detail_show_band(d, MSP2807_BAND_H)) return false;
    }
    reader.picture.cache_band = next;
    return true;
}

static const char *render_detail(detail_draw_t mode, int step) {
    const int64_t start = esp_timer_get_time();
    epub_result_t staged = stage_detail();
    reader.problem = epub_result(reader.book);
    if (staged == EPUB_UNSUPPORTED) return "Image too large for detail";
    if (staged == EPUB_MEMORY) return "Not enough memory for detail";
    if (staged != EPUB_OK) return "Image detail cache unavailable";
    const int64_t staged_at = esp_timer_get_time();
    const unsigned view_x = mode == DETAIL_COLUMNS ?
                            reader.picture.shown_x + step : reader.picture.x;
    const unsigned zoom = reader.picture.zoom;
    const epub_raster_t format = reader.picture.format;
    const detail_scale_t scale = detail_scale(zoom);
    const bool scaled = zoom != DETAIL_NATIVE_ZOOM;
    pjpg_crop crop = {view_x, reader.picture.y,
                      detail_source_span(DETAIL_WIDTH, scale),
                      detail_source_span(DETAIL_HEIGHT, scale)};
    if (mode == DETAIL_COLUMNS) {
        crop.width = (unsigned)abs(step);
        if (step > 0) crop.x += DETAIL_WIDTH - crop.width;
    } else if (mode == DETAIL_ROWS) {
        if (step > 0) crop.y += DETAIL_HEIGHT - DETAIL_STEP;
        crop.height = DETAIL_STEP;
    }
    if (crop.width > reader.picture.source_width - crop.x)
        crop.width = reader.picture.source_width - crop.x;
    if (crop.height > reader.picture.source_height - crop.y)
        crop.height = reader.picture.source_height - crop.y;
    pjpg_crop decoder_crop = crop;
    detail_scale_t decoder_scale = scale;
    unsigned shrink = 0;
    if (!zoom && format == EPUB_RASTER_BASELINE) {
        while (shrink < 3 && decoder_scale.num * 2 <= scale.den &&
               decoder_crop.width >= 2 && decoder_crop.height >= 2) {
            shrink++;
            decoder_scale.num *= 2;
            decoder_crop.width /= 2;
            decoder_crop.height /= 2;
        }
    }
    unsigned width = detail_scaled_span(decoder_crop.width, decoder_scale);
    unsigned height = detail_scaled_span(decoder_crop.height, decoder_scale);
    if (width > DETAIL_WIDTH) width = DETAIL_WIDTH;
    if (height > DETAIL_HEIGHT) height = DETAIL_HEIGHT;
    detail_display_t display = {.width = width, .height = height, .hash = 2166136261u,
                                .last_yield = esp_timer_get_time(), .edge = mode != DETAIL_FULL,
                                .scale = decoder_scale};
    unsigned buffer_rows = MSP2807_BAND_H;
    if (mode == DETAIL_COLUMNS) buffer_rows = height;
    else if (mode == DETAIL_FULL) {
        unsigned tile_rows = format == EPUB_RASTER_PNG ? 1 : DETAIL_MCU_HEIGHT;
        if (scaled) buffer_rows += detail_scaled_span(tile_rows >> shrink, decoder_scale) - 1;
        else if (crop.y % tile_rows) buffer_rows += tile_rows - 1;
    }
    if (buffer_rows > height) buffer_rows = height;
    if (mode == DETAIL_FULL) detail_drop_cache();
    display.pixels = malloc(width * buffer_rows * sizeof(*display.pixels));
    if (!display.pixels) return "Not enough memory for detail";
    detail_display = &display;
    pjpg_status result = PJPG_OK;
    if (format == EPUB_RASTER_PROGRESSIVE && !reader.picture.decoder) {
        result = pjpg_detail_open(&reader.picture.decoder, detail_read, &reader.picture.staging_fd,
                                   reader.picture.staged_size);
        ESP_LOGI(TAG, "JPEG_HEAP free=%u largest=%u",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
    if (mode == DETAIL_FULL) {
        reader.picture.cache_column = reader.picture.cache_band = 0;
        display.seed_cache = !scaled && width == DETAIL_WIDTH &&
                             reader.picture.source_height > DETAIL_HEIGHT;
    } else if (mode == DETAIL_ROWS) {
        display.tiles = malloc(DETAIL_CACHE_COLUMNS * DETAIL_TILE_BYTES);
        if (!display.tiles) result = PJPG_ABORTED;
    }
    pjpg_info info;
    unsigned blocks = 0;
    if (result == PJPG_OK) {
        pjpg_tile_fn tile = scaled ? detail_scaled_tile : detail_tile;
        if (format == EPUB_RASTER_PROGRESSIVE) {
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
            pjpg_detail_probe_reset(!reader.picture.scalar_idct);
#endif
            result = pjpg_detail_crop(reader.picture.decoder, crop, tile, &display, &info, &blocks);
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
            pjpg_detail_probe_t probe = pjpg_detail_probe_read();
            ESP_LOGI(TAG, "JPEG_IDCT scalar=%d cycles=%lu blocks=%lu dc=%lu pie=%lu wide=%lu",
                     reader.picture.scalar_idct, (unsigned long)probe.cycles,
                     (unsigned long)probe.blocks, (unsigned long)probe.dc_only,
                     (unsigned long)probe.pie, (unsigned long)probe.wide);
            pjpg_detail_probe_reset(true);
#endif
        } else {
            uint32_t offset = 0;
            if (format == EPUB_RASTER_PNG)
                result = epub_png_decode(detail_stream_read, &offset, &crop, tile,
                                          &display, &info, &blocks);
            else if (format == EPUB_RASTER_SVG)
                result = epub_svg_decode(detail_stream_read, &offset, &crop, tile,
                                          &display, &info, &blocks);
            else if (format == EPUB_RASTER_BASELINE_GRAY)
                result = epub_gray_baseline(detail_stream_read, &offset, &crop, tile,
                                             &display, &info, &blocks);
            else
                result = epub_baseline_reduced(detail_stream_read, &offset, &decoder_crop,
                                                shrink, tile, &display, &info, &blocks);
        }
    }
    unsigned shift = 0;
    if (result == PJPG_OK) {
        if (mode == DETAIL_COLUMNS) {
            shift = (reader.picture.shift + DETAIL_WIDTH + step) % DETAIL_WIDTH;
            unsigned target = step > 0 ? reader.picture.shift : shift;
            for (unsigned i = 0; i < width * height; i++)
                display.hash = (display.hash ^ display.pixels[i]) * 16777619u;
            display.spi_error = !msp2807_scroll_x(shift, target, 0, width, height, display.pixels);
            if (!display.spi_error && reader.picture.cache_valid)
                detail_cache_shift_columns(&display, step);
        } else if (mode == DETAIL_ROWS) {
            if (!detail_cache_shift_rows(&display, step)) {
                detail_drop_cache();
                result = PJPG_ABORTED;
            }
        } else {
            reader.picture.cache_valid = display.seed_cache;
            if (display.band < MSP2807_BANDS) {
                display.rows = 0;
                display.spi_error = !msp2807_present_bands(
                    MSP2807_ALL_BANDS & ~((1u << display.band) - 1), detail_band_strip);
                display.band = MSP2807_BANDS;
            }
        }
    }
    detail_display = NULL;
    free(display.tiles);
    free(display.pixels);
    if (display.spi_error) return "External display write failed";
    if (display.io_error) return "Image detail cache read failed";
    if (result == PJPG_ABORTED) return "Not enough memory for detail";
    if (result != PJPG_OK) return "Image detail unavailable";
    reader.picture.shown_x = view_x;
    reader.picture.shown_y = reader.picture.y;
    reader.picture.shown_zoom = zoom;
    reader.picture.shift = shift;
    reader.picture.detail_shown = true;
    ESP_LOGI(TAG, "JPEG_DETAIL %u,%u %ux%u hash=%08lx ms=%lld stage_ms=%lld blocks=%u "
             "shift=%u panel_pixels=%u cache=%u", crop.x, crop.y, width, height,
             (unsigned long)display.hash, (long long)((esp_timer_get_time() - start) / 1000),
             (long long)((staged_at - start) / 1000), blocks, shift,
             mode == DETAIL_COLUMNS ? width * height : MSP2807_WIDTH * display.band * MSP2807_BAND_H,
             reader.picture.cache_valid);
    if (scaled)
        ESP_LOGI(TAG, "IMAGE_ZOOM %u percent source=%u,%u %ux%u lcd=%ux%u",
                 detail_percent[zoom], crop.x, crop.y, crop.width, crop.height, width, height);
    return NULL;
}

static const char *render_detail_columns(int dx) {
    unsigned height = reader.picture.source_height;
    if (height > DETAIL_HEIGHT) height = DETAIL_HEIGHT;
    const unsigned bytes_per_column = height * sizeof(uint16_t);
    while (dx) {
        unsigned count = (unsigned)abs(dx);
        if (count > DETAIL_MAX_SCROLL_COLUMNS) count = DETAIL_MAX_SCROLL_COLUMNS;
        unsigned fit = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / bytes_per_column;
        if (count > fit && fit < DETAIL_STEP && reader.picture.cache_valid) {
            detail_drop_cache();
            fit = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / bytes_per_column;
        }
        if (count > fit) count = fit >= DETAIL_STEP ? fit / DETAIL_STEP * DETAIL_STEP : fit;
        if (!count) return "Not enough memory for detail";
        int step = dx > 0 ? (int)count : -(int)count;
        const char *error = render_detail(DETAIL_COLUMNS, step);
        if (error) return error;
        dx -= step;
    }
    return NULL;
}
#endif

void epub_reader_draw(void) {
    load_picture();
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    if (reader.external_dirty && external_ready()) {
        bool in_detail = reader.book && reader.picture.detail;
        bool shown = (in_detail && reader.picture.detail_shown) ||
                     msp2807_present_bands(MSP2807_ALL_BANDS, external_strip);
        if (shown && in_detail) {
            int dx = (int)reader.picture.x - (int)reader.picture.shown_x;
            int dy = (int)reader.picture.y - (int)reader.picture.shown_y;
            detail_draw_t mode = DETAIL_FULL;
            bool changed_zoom = reader.picture.zoom != reader.picture.shown_zoom;
#ifdef CONFIG_KOBAKO_EPUB_JPEG_PIE_PROBE
            changed_zoom |= reader.picture.repeat_detail;
            reader.picture.repeat_detail = false;
#endif
            bool native = reader.picture.zoom == DETAIL_NATIVE_ZOOM && !changed_zoom;
            if (native && can_scroll_detail(dx)) mode = DETAIL_COLUMNS;
            else if (native && reader.picture.detail_shown && reader.picture.cache_valid && !dx &&
                     (dy == DETAIL_STEP || dy == -DETAIL_STEP)) mode = DETAIL_ROWS;
            if (mode == DETAIL_COLUMNS)
                reader.picture.detail_notice = render_detail_columns(dx);
            else if (!reader.picture.detail_shown || changed_zoom || dx || dy)
                reader.picture.detail_notice = render_detail(mode, dy);
            if (mode != DETAIL_FULL && reader.picture.detail_notice &&
                msp2807_present_bands(MSP2807_ALL_BANDS, external_strip))
                reader.picture.detail_notice = render_detail(DETAIL_FULL, 0);
            if (reader.picture.detail_notice) {
                ESP_LOGW(TAG, "%s", reader.picture.detail_notice);
                reader.picture.detail = false;
                close_detail_file();
                shown = msp2807_present_bands(MSP2807_ALL_BANDS, external_strip);
            }
        }
        if (!shown && reader.book && reader.wide) {
            reader.wide = false;
            present_chapter(reader.mark.chapter, reader.mark.offset);
            load_picture();
        }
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
