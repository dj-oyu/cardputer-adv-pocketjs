#include "epub.h"
#include "utf8.h"
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "miniz.h"
#else
#include <zlib.h>
#endif

enum {
    PATH_CAP = EPUB_MEMBER_PATH_MAX, ID_CAP = 128, TAG_CAP = 768, TITLE_CAP = 128,
    INPUT_SIZE = 1024, WINDOW_SIZE = 32768,
    ZIP_STORED = 0, ZIP_DEFLATE = 8,
    MAX_XML_BYTES = 16 * 1024 * 1024, INLINE_SVG_PREFIX = 31,
    MAX_CSS_BYTES = 16 * 1024
};

typedef struct {
    uint32_t header, packed, size, crc;
    uint16_t method;
} member_t;

typedef struct {
    char data[TAG_CAP];
    char *name, *attrs;
    bool closing, empty;
} tag_t;

typedef struct {
    uint32_t pending, svg_start;
    unsigned hidden, svg_depth, caption_depth;
    bool head, head_hidden, body, emitted, at_line_start, space, newline;
    bool pre, pre_first, pending_literal, svg_shape, svg_raster;
    epub_css_stack_t styles;
} xhtml_state_t;

struct epub {
    FILE *file;
    uint32_t central, central_size;
    uint16_t members;
    char package[PATH_CAP], title[TITLE_CAP];
    char chapter[PATH_CAP], image[PATH_CAP];
    unsigned chapters;
    epub_result_t error;

    member_t member;
    uint32_t file_next, packed_left, produced, crc;
    size_t in_pos, in_end, out_pos, out_end, wrap;
    bool done;
#ifdef ESP_PLATFORM
    tinfl_decompressor inflate;
#else
    z_stream inflate;
    bool inflate_live;
#endif
    uint8_t input[INPUT_SIZE], window[WINDOW_SIZE];

    int pushed;
    xhtml_state_t text;
    epub_css_t css;
};

static unsigned le16(const uint8_t *p) {
    return p[0] | (unsigned)p[1] << 8;
}

static uint32_t le32(const uint8_t *p) {
    return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static void fail(epub_t *book, epub_result_t why) {
    if (book->error == EPUB_OK) book->error = why;
}

static bool read_at(epub_t *book, uint32_t offset, void *out, size_t len) {
#if LONG_MAX < UINT32_MAX
    if (offset > LONG_MAX) {
        fail(book, EPUB_UNSUPPORTED);
        return false;
    }
#endif
    if (fseek(book->file, (long)offset, SEEK_SET) != 0) {
        fail(book, EPUB_IO);
        return false;
    }
    if (fread(out, 1, len, book->file) == len) return true;
    fail(book, ferror(book->file) ? EPUB_IO : EPUB_BAD);
    return false;
}

static bool zip_directory(epub_t *book) {
    if (fseek(book->file, 0, SEEK_END) != 0) {
        fail(book, EPUB_IO);
        return false;
    }
    long length = ftell(book->file);
    if (length < 22 || (unsigned long)length > UINT32_MAX) return false;
    uint32_t end = (uint32_t)length;
    uint32_t lowest = end > 65557 ? end - 65557 : 0;
    uint8_t block[256 + 3], record[22];
    // Search backwards in overlapping blocks so a ZIP comment need not fit in RAM.
    for (uint32_t top = end - 21; top > lowest;) {
        uint32_t start = top - lowest > 256 ? top - 256 : lowest;
        if (!read_at(book, start, block, top - start + 3)) return false;
        for (uint32_t i = top - start; i-- > 0;) {
            if (le32(block + i) != 0x06054b50u) continue;
            uint32_t at = start + i;
            if (!read_at(book, at, record, sizeof(record))) return false;
            if (le16(record + 20) != end - at - 22) continue;
            if (le16(record + 4) || le16(record + 6) ||
                le16(record + 8) != le16(record + 10) ||
                le16(record + 10) == UINT16_MAX ||
                le32(record + 12) == UINT32_MAX || le32(record + 16) == UINT32_MAX) {
                fail(book, EPUB_UNSUPPORTED);
                return false;
            }
            book->members = le16(record + 10);
            book->central_size = le32(record + 12);
            book->central = le32(record + 16);
            return book->members && book->central <= at &&
                   book->central_size <= at - book->central;
        }
        top = start;
    }
    return false;
}

static bool zip_find(epub_t *book, const char *name, member_t *found) {
    uint32_t offset = book->central, end = offset + book->central_size;
    size_t want = strlen(name);
    uint8_t header[46];
    char entry[PATH_CAP];
    for (unsigned i = 0; i < book->members; i++) {
        if (end - offset < sizeof(header) ||
            !read_at(book, offset, header, sizeof(header)) ||
            le32(header) != 0x02014b50u) break;
        unsigned n = le16(header + 28);
        uint32_t span = sizeof(header) + n + le16(header + 30) + le16(header + 32);
        if (span > end - offset) break;
        if (n == want) {
            if (!read_at(book, offset + sizeof(header), entry, n)) return false;
            if (memcmp(entry, name, n) == 0) {
                *found = (member_t){
                    .header = le32(header + 42), .packed = le32(header + 20),
                    .size = le32(header + 24), .crc = le32(header + 16),
                    .method = le16(header + 10)
                };
                if ((le16(header + 8) & 0x41) || le16(header + 34) ||
                    (found->method != ZIP_STORED && found->method != ZIP_DEFLATE) ||
                    found->size > MAX_XML_BYTES) {
                    fail(book, EPUB_UNSUPPORTED);
                    return false;
                }
                return true;
            }
        }
        offset += span;
    }
    fail(book, EPUB_BAD);
    return false;
}

static bool zip_start(epub_t *book, member_t member) {
    uint8_t local[30];
    if (member.header > book->central ||
        book->central - member.header < sizeof(local) ||
        !read_at(book, member.header, local, sizeof(local)) ||
        le32(local) != 0x04034b50u || le16(local + 8) != member.method ||
        (le16(local + 6) & 0x41)) {
        fail(book, EPUB_BAD);
        return false;
    }
    unsigned header_len = sizeof(local) + le16(local + 26) + le16(local + 28);
    if (header_len > book->central - member.header ||
        member.packed > book->central - member.header - header_len ||
        (member.method == ZIP_STORED && member.packed != member.size)) {
        fail(book, EPUB_BAD);
        return false;
    }

#ifdef ESP_PLATFORM
    tinfl_init(&book->inflate);
#else
    if (book->inflate_live) inflateEnd(&book->inflate);
    book->inflate_live = false;
    if (member.method == ZIP_DEFLATE) {
        memset(&book->inflate, 0, sizeof(book->inflate));
        if (inflateInit2(&book->inflate, -MAX_WBITS) != Z_OK) {
            fail(book, EPUB_MEMORY);
            return false;
        }
        book->inflate_live = true;
    }
#endif
    book->member = member;
    book->file_next = member.header + header_len;
    book->packed_left = member.packed;
    book->produced = book->crc = 0;
    book->in_pos = book->in_end = book->out_pos = book->out_end = book->wrap = 0;
    book->pushed = -1;
    book->done = false;
    return true;
}

static bool zip_refill(epub_t *book) {
    while (!book->done && book->error == EPUB_OK) {
        if (book->in_pos == book->in_end && book->packed_left) {
            size_t n = book->packed_left < INPUT_SIZE ? book->packed_left : INPUT_SIZE;
            if (!read_at(book, book->file_next, book->input, n)) return false;
            book->file_next += n;
            book->packed_left -= n;
            book->in_pos = 0;
            book->in_end = n;
        }
        size_t in = book->in_end - book->in_pos;
        size_t out = WINDOW_SIZE - book->wrap;
        uint8_t *data = book->window + book->wrap;
        if (book->member.method == ZIP_STORED) {
            out = in;
            memcpy(data, book->input + book->in_pos, out);
            book->done = !book->packed_left;
        } else {
#ifdef ESP_PLATFORM
            tinfl_status rc = tinfl_decompress(&book->inflate, book->input + book->in_pos,
                                               &in, book->window, data, &out,
                                               book->packed_left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            if (rc < TINFL_STATUS_DONE) return false;
            book->done = rc == TINFL_STATUS_DONE;
#else
            z_stream *stream = &book->inflate;
            stream->next_in = book->input + book->in_pos;
            stream->avail_in = in;
            stream->next_out = data;
            stream->avail_out = out;
            int rc = inflate(stream, Z_NO_FLUSH);
            in -= stream->avail_in;
            out -= stream->avail_out;
            if (rc != Z_OK && rc != Z_STREAM_END) return false;
            book->done = rc == Z_STREAM_END;
#endif
        }
        if (out > book->member.size - book->produced ||
            (!in && !out && !book->done)) return false;
        book->in_pos += in;
        book->produced += out;
#ifdef ESP_PLATFORM
        book->crc = mz_crc32(book->crc, data, out);
#else
        book->crc = crc32(book->crc, data, out);
#endif
        if (book->done && (book->produced != book->member.size ||
                           book->crc != book->member.crc ||
                           book->packed_left || book->in_pos != book->in_end)) return false;
        book->out_pos = book->wrap;
        book->out_end = book->wrap + out;
        book->wrap = book->out_end == WINDOW_SIZE ? 0 : book->out_end;
        if (out) return true;
    }
    return book->error == EPUB_OK;
}

static int byte(epub_t *book) {
    if (book->pushed >= 0) {
        int c = book->pushed;
        book->pushed = -1;
        return c;
    }
    if (book->out_pos == book->out_end && !zip_refill(book)) fail(book, EPUB_BAD);
    if (book->error != EPUB_OK || book->out_pos == book->out_end) return -1;
    return book->window[book->out_pos++];
}

static size_t zip_read(void *context, uint8_t *data, size_t count) {
    epub_t *book = context;
    size_t used = 0;
    while (used < count) {
        if (book->out_pos == book->out_end && !zip_refill(book)) fail(book, EPUB_BAD);
        size_t available = book->out_end - book->out_pos;
        if (book->error != EPUB_OK || !available) break;
        size_t take = count - used < available ? count - used : available;
        if (data) memcpy(data + used, book->window + book->out_pos, take);
        book->out_pos += take;
        used += take;
    }
    return used;
}

static bool white(int c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static unsigned hex(int c) {
    if (c >= '0' && c <= '9') return (unsigned)(c - '0');
    if (c >= 'a' && c <= 'f') return 10u + (unsigned)(c - 'a');
    if (c >= 'A' && c <= 'F') return 10u + (unsigned)(c - 'A');
    return 16;
}

unsigned epub_encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 63));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | cp >> 12);
        out[1] = (char)(0x80 | (cp >> 6 & 63));
        out[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    out[0] = (char)(0xf0 | cp >> 18);
    out[1] = (char)(0x80 | (cp >> 12 & 63));
    out[2] = (char)(0x80 | (cp >> 6 & 63));
    out[3] = (char)(0x80 | (cp & 63));
    return 4;
}

static uint32_t entity(const char *name) {
    static const struct { const char *name; uint32_t cp; } named[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''},
        {"nbsp", 0xa0}, {"copy", 0xa9}, {"mdash", 0x2014}, {"ndash", 0x2013},
        {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201c},
        {"rdquo", 0x201d}, {"hellip", 0x2026}
    };
    if (*name != '#') {
        for (unsigned i = 0; i < sizeof(named) / sizeof(named[0]); i++)
            if (!strcmp(name, named[i].name)) return named[i].cp;
        return 0;
    }
    name++;
    unsigned base = 10;
    if (*name == 'x' || *name == 'X') {
        base = 16;
        name++;
    }
    uint32_t cp = 0;
    for (; *name; name++) {
        unsigned digit = hex(*name);
        if (digit >= base || cp > 0x10ffff / base) return 0;
        cp = cp * base + digit;
    }
    return cp <= 0x10ffff && !(cp >= 0xd800 && cp <= 0xdfff) ? cp : 0;
}

static uint32_t text_scalar(epub_t *book, int c) {
    if (c == '&') {
        char name[20];
        unsigned n = 0;
        for (int next; (next = byte(book)) >= 0;) {
            if (next == ';') {
                name[n] = 0;
                uint32_t cp = entity(name);
                return cp ? cp : 0xfffd;
            }
            if (n == sizeof(name) - 1 || (!isalnum(next) && next != '#')) {
                book->pushed = next;
                break;
            }
            name[n++] = (char)next;
        }
        return '&';
    }
    if (c < 0x80) return (uint32_t)c;
    unsigned length = c < 0xc2 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : c <= 0xf4 ? 4 : 1;
    if (length == 1) return 0xfffd;
    char seq[4] = {(char)c};
    uint32_t cp = (uint32_t)c & (0x7fu >> length);
    for (unsigned i = 1; i < length; i++) {
        int next = byte(book);
        if (next < 0 || !utf8_is_cont((char)next)) {
            book->pushed = next;
            return 0xfffd;
        }
        seq[i] = (char)next;
        cp = (cp << 6) | ((unsigned)next & 63);
    }
    return utf8_valid(seq, length) ? cp : 0xfffd;
}

static void skip_until(epub_t *book, unsigned a, unsigned b, unsigned c) {
    unsigned tail = 0;
    unsigned mask = a ? 0xffffffu : 0xffffu;
    for (int next; (next = byte(book)) >= 0;) {
        tail = ((tail << 8) | (unsigned)next) & mask;
        if (tail == ((a << 16) | (b << 8) | c)) return;
    }
    fail(book, EPUB_BAD);
}

// Called after '<'. Namespace prefixes are irrelevant to the OCF/OPF fields.
static bool read_tag(epub_t *book, tag_t *tag) {
    tag->name = tag->attrs = NULL;
    tag->closing = tag->empty = false;
    int c = byte(book);
    if (c == '!') {
        c = byte(book);
        if (c == '-') {
            if (byte(book) == '-') skip_until(book, '-', '-', '>');
            else fail(book, EPUB_BAD);
            return false;
        }
        if (c == '[') {
            skip_until(book, ']', ']', '>');
            return false;
        }
        // Skip declarations without expanding document-defined entities.
        unsigned depth = 0;
        int quote = 0;
        for (; c >= 0; c = byte(book)) {
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') quote = c;
            else if (c == '[') depth++;
            else if (c == ']' && depth) depth--;
            else if (c == '>' && !depth) return false;
        }
        fail(book, EPUB_BAD);
        return false;
    }
    if (c == '?') {
        skip_until(book, 0, '?', '>');
        return false;
    }

    tag->closing = c == '/';
    if (tag->closing) c = byte(book);
    size_t n = 0;
    bool truncated = false;
    int quote = 0, last = 0;
    for (; c >= 0; c = byte(book)) {
        if (!quote && c == '>') break;
        if (quote == c) quote = 0;
        else if (!quote && (c == '"' || c == '\'')) quote = c;
        if (!white(c)) last = c;
        if (n + 1 < sizeof(tag->data)) tag->data[n++] = (char)c;
        else truncated = true;
    }
    if (c < 0) {
        fail(book, EPUB_BAD);
        return false;
    }
    tag->data[n] = 0;
    tag->empty = last == '/';
    char *p = tag->data;
    while (white((unsigned char)*p)) p++;
    tag->name = p;
    while (*p && !white((unsigned char)*p) && *p != '/') {
        if (*p == ':') tag->name = p + 1;
        p++;
    }
    if (!*tag->name) return false;
    if (*p) *p++ = 0;
    tag->attrs = truncated ? p + strlen(p) : p;
    return true;
}

static bool attribute(const tag_t *tag, const char *name, char *out, size_t cap) {
    const char *p = tag->attrs;
    size_t want = strlen(name);
    while (p && *p) {
        while (white((unsigned char)*p)) p++;
        const char *key = p;
        while (*p && *p != '=' && !white((unsigned char)*p)) p++;
        size_t key_len = p - key;
        while (white((unsigned char)*p)) p++;
        if (*p != '=') return false;
        p++;
        while (white((unsigned char)*p)) p++;
        char quote = *p;
        if (quote != '\'' && quote != '"') return false;
        const char *start = ++p;
        while (*p && *p != quote) p++;
        if (!*p) return false;
        const char *end = p++;
        if (key_len != want || memcmp(key, name, want)) continue;
        size_t used = 0;
        while (start < end) {
            if (*start == '&') {
                const char *semi = memchr(start, ';', end - start);
                char label[20], encoded[4];
                if (!semi || (size_t)(semi - start) >= sizeof(label)) return false;
                memcpy(label, start + 1, semi - start - 1);
                label[semi - start - 1] = 0;
                uint32_t cp = entity(label);
                if (!cp) return false;
                unsigned size = epub_encode(cp, encoded);
                if (size >= cap - used) return false;
                memcpy(out + used, encoded, size);
                used += size;
                start = semi + 1;
            } else {
                if (used + 1 >= cap) return false;
                out[used++] = *start++;
            }
        }
        if (!used) return false;
        out[used] = 0;
        return true;
    }
    return false;
}

static bool resolve(const char *base, const char *href, char out[PATH_CAP]) {
    // Only local ZIP paths are used. Decode percent escapes before checking
    // components so escaped traversal and escaped separators follow one rule.
    const char *slash = strrchr(base, '/');
    size_t used = slash ? (size_t)(slash - base + 1) : 0;
    memcpy(out, base, used);
    char relative[PATH_CAP];
    size_t n = 0;
    for (; *href && *href != '#' && *href != '?'; href++) {
        unsigned c = (unsigned char)*href;
        if (c == '%') {
            if (!href[1] || !href[2] || hex(href[1]) >= 16 || hex(href[2]) >= 16) return false;
            c = hex(href[1]) * 16 + hex(href[2]);
            href += 2;
        }
        if (c <= 0x1f || c == '\\' || c == ':' || n + 1 >= sizeof(relative)) return false;
        relative[n++] = (char)c;
    }
    if (!n || relative[0] == '/') return false;
    relative[n] = 0;
    for (const char *p = relative; *p;) {
        const char *end = strchr(p, '/');
        if (!end) end = p + strlen(p);
        size_t size = end - p;
        if (size == 2 && p[0] == '.' && p[1] == '.') {
            if (!used) return false;
            used--;
            while (used && out[used - 1] != '/') used--;
        } else if (size && !(size == 1 && p[0] == '.')) {
            if (size + (bool)*end >= PATH_CAP - used) return false;
            memcpy(out + used, p, size);
            used += size;
            if (*end) out[used++] = '/';
        }
        p = *end ? end + 1 : end;
    }
    if (!used || out[used - 1] == '/') return false;
    out[used] = 0;
    return true;
}

static bool start_path(epub_t *book, const char *path) {
    member_t member;
    return zip_find(book, path, &member) && zip_start(book, member);
}

typedef struct {
    member_t member;
    size_t consumed;
    int pushed;
} zip_position_t;

static zip_position_t zip_position(const epub_t *book) {
    return (zip_position_t){book->member, book->produced - (book->out_end - book->out_pos),
                            book->pushed};
}

static epub_result_t zip_restore(epub_t *book, zip_position_t chapter, epub_result_t result) {
    // Regenerate consumed ZIP output with the same dictionary, preserving XHTML parser state.
    book->error = EPUB_OK;
    if (!zip_start(book, chapter.member) || zip_read(book, NULL, chapter.consumed) != chapter.consumed)
        fail(book, EPUB_BAD);
    book->pushed = chapter.pushed;
    return book->error == EPUB_OK ? result : book->error;
}

static void css_link(epub_t *book, const tag_t *tag) {
    char relation[24], media[24], href[PATH_CAP], path[PATH_CAP];
    if (tag->closing || strcmp(tag->name, "link") ||
        !attribute(tag, "rel", relation, sizeof(relation)) || strcasecmp(relation, "stylesheet") ||
        (attribute(tag, "media", media, sizeof(media)) && strcasecmp(media, "all") && strcasecmp(media, "screen")) ||
        !attribute(tag, "href", href, sizeof(href)) || !resolve(book->chapter, href, path)) return;

    const zip_position_t chapter = zip_position(book);
    if (start_path(book, path) && book->member.size && book->member.size <= MAX_CSS_BYTES) {
        size_t size = book->member.size;
        char *source = malloc(size + 1);
        if (source) {
            if (zip_read(book, (uint8_t *)source, size) == size && !zip_read(book, NULL, 1) &&
                book->done && book->error == EPUB_OK) {
                source[size] = 0;
                epub_css_sheet(&book->css, source);
            }
            free(source);
        }
    }
    const epub_result_t result = book->error;
    zip_restore(book, chapter, result);
    if (result == EPUB_IO) fail(book, result);
}

static epub_raster_t image_format(const char *path) {
    if (path[0] == INLINE_SVG_PREFIX) return EPUB_RASTER_SVG;
    const char *ext = strrchr(path, '.');
    char name[6];
    if (!ext) return EPUB_RASTER_NONE;
    size_t n = strlen(ext);
    if (n >= sizeof(name)) return EPUB_RASTER_NONE;
    for (size_t i = 0; i <= n; i++) name[i] = (char)tolower((unsigned char)ext[i]);
    if (!strcmp(name, ".jpg") || !strcmp(name, ".jpeg")) return EPUB_RASTER_PROGRESSIVE;
    if (!strcmp(name, ".png")) return EPUB_RASTER_PNG;
    if (!strcmp(name, ".svg")) return EPUB_RASTER_SVG;
    return EPUB_RASTER_NONE;
}

typedef struct {
    epub_t *book;
    uint32_t left;
} image_slice_t;

static size_t image_slice_read(void *context, uint8_t *out, size_t count) {
    image_slice_t *slice = context;
    if (count > slice->left) count = slice->left;
    size_t got = zip_read(slice->book, out, count);
    slice->left -= got;
    return got;
}

static bool open_image(epub_t *book, const char *path, zip_position_t chapter,
                       uint32_t *size, bool *is_slice) {
    *is_slice = path[0] == INLINE_SVG_PREFIX;
    if (!*is_slice) {
        if (!start_path(book, path)) return false;
        *size = book->member.size;
        return true;
    }
    char *end;
    unsigned long offset = strtoul(path + 1, &end, 10);
    if (*end != ':') goto bad;
    unsigned long length = strtoul(end + 1, &end, 10);
    if (*end || !length || offset > chapter.member.size ||
        length > chapter.member.size - offset ||
        !zip_start(book, chapter.member) || zip_read(book, NULL, offset) != offset) goto bad;
    *size = (uint32_t)length;
    return true;
bad:
    fail(book, EPUB_BAD);
    return false;
}

static bool jpeg_dimensions(epub_t *book, unsigned *width, unsigned *height,
                            epub_raster_t *format) {
    if (byte(book) != 255 || byte(book) != 216) return false;
    unsigned left = 256 * 1024;
    while (left >= 4) {
        if (byte(book) != 255) return false;
        int marker;
        do { marker = byte(book); } while (--left && marker == 255);
        if (left < 3 || marker == 218 || marker == 217 || marker <= 0) return false;
        int hi = byte(book), lo = byte(book);
        if (hi < 0 || lo < 0) return false;
        unsigned length = (unsigned)hi * 256 + (unsigned)lo;
        if (length < 2 || length >= left) return false;
        if (marker == 192 || marker == 193 || marker == 194) {
            uint8_t frame[6];
            if (length < 8 || zip_read(book, frame, sizeof(frame)) != sizeof(frame)) return false;
            *height = frame[1] * 256u + frame[2];
            *width = frame[3] * 256u + frame[4];
            *format = EPUB_RASTER_NONE;
            if (frame[0] == 8 && (frame[5] == 1 || frame[5] == 3)) {
                if (marker == 194) *format = EPUB_RASTER_PROGRESSIVE;
                if (marker == 192) *format = frame[5] == 1 ?
                    EPUB_RASTER_BASELINE_GRAY : EPUB_RASTER_BASELINE;
            }
            return *width && *height;
        }
        if (zip_read(book, NULL, length - 2) != length - 2) return false;
        left -= length + 1;
    }
    return false;
}

static bool png_dimensions(epub_t *book, unsigned *width, unsigned *height) {
    static const uint8_t ihdr[] = {137,80,78,71,13,10,26,10,0,0,0,13,'I','H','D','R'};
    uint8_t head[24];
    if (zip_read(book, head, sizeof(head)) != sizeof(head) || memcmp(head, ihdr, sizeof(ihdr)) ||
        head[16] || head[17] || head[20] || head[21]) return false;
    *width = head[18] * 256u + head[19];
    *height = head[22] * 256u + head[23];
    return *width && *height;
}

epub_result_t epub_image_info(epub_t *book, const char *path, unsigned *width,
                              unsigned *height, epub_raster_t *detected) {
    *width = *height = 0;
    *detected = EPUB_RASTER_NONE;
    if (book->error != EPUB_OK) return book->error;
    epub_raster_t format = image_format(path);
    if (format == EPUB_RASTER_NONE) return EPUB_UNSUPPORTED;
    const zip_position_t chapter = zip_position(book);
    uint32_t size;
    bool is_slice;
    epub_result_t result = EPUB_UNSUPPORTED;
    if (open_image(book, path, chapter, &size, &is_slice)) {
        bool known;
        if (format == EPUB_RASTER_PNG) known = png_dimensions(book, width, height);
        else if (format == EPUB_RASTER_SVG) {
            image_slice_t slice = {book, size};
            pjpg_info info;
            known = epub_svg_decode(image_slice_read, &slice, NULL, NULL, NULL,
                                    &info, NULL) == PJPG_OK;
            *width = info.width;
            *height = info.height;
        } else known = jpeg_dimensions(book, width, height, &format);
        if (known) result = EPUB_OK;
    }
    if (book->error != EPUB_OK) result = book->error;
    result = zip_restore(book, chapter, result);
    if (result == EPUB_IO) fail(book, result);
    if (result == EPUB_OK) *detected = format;
    return result;
}

epub_result_t epub_image_dimensions(epub_t *book, const char *path,
                                     unsigned *width, unsigned *height) {
    epub_raster_t format;
    return epub_image_info(book, path, width, height, &format);
}

epub_result_t epub_preview_image(epub_t *book, const char *path, pjpg_tile_fn tile,
                                 void *output, pjpg_info *info, epub_raster_t *format) {
    *format = EPUB_RASTER_NONE;
    if (book->error != EPUB_OK) return book->error;
    const zip_position_t chapter = zip_position(book);
    epub_result_t result;
    epub_raster_t candidate = image_format(path);
    if (candidate == EPUB_RASTER_NONE) return EPUB_UNSUPPORTED;
    uint32_t size;
    bool is_slice;
    if (open_image(book, path, chapter, &size, &is_slice)) {
        pjpg_status status;
        if (candidate == EPUB_RASTER_PNG)
            status = epub_png_decode(zip_read, book, NULL, tile, output, info, NULL);
        else if (candidate == EPUB_RASTER_SVG) {
            image_slice_t slice = {book, size};
            status = epub_svg_decode(image_slice_read, &slice, NULL, tile, output, info, NULL);
        }
        else {
            status = pjpg_dc_preview(zip_read, book, tile, output, info);
            if (status == PJPG_UNSUPPORTED && book->error == EPUB_OK &&
                zip_start(book, book->member)) {
                status = epub_baseline_decode(zip_read, book, NULL, tile, output, info, NULL);
                candidate = EPUB_RASTER_BASELINE;
                if (status == PJPG_UNSUPPORTED && book->error == EPUB_OK &&
                    zip_start(book, book->member)) {
                    status = epub_gray_baseline(zip_read, book, NULL, tile, output, info, NULL);
                    candidate = EPUB_RASTER_BASELINE_GRAY;
                }
            }
        }
        if (status == PJPG_OK) *format = candidate;
        result = status == PJPG_OK ? EPUB_OK :
                 status == PJPG_UNSUPPORTED ? EPUB_UNSUPPORTED :
                 status == PJPG_ABORTED ? EPUB_MEMORY : EPUB_BAD;
        if (book->error != EPUB_OK) result = book->error;
    } else result = book->error;

    return zip_restore(book, chapter, result);
}

typedef struct {
    epub_t *book;
    epub_image_continue_fn keep_reading;
    void *context;
} page_jpeg_source_t;

static size_t page_jpeg_read(void *context, uint8_t *dest, size_t size) {
    page_jpeg_source_t *source = context;
    size_t done = 0;
    while (done < size && source->keep_reading(source->context)) {
        size_t amount = size - done;
        if (amount > INPUT_SIZE) amount = INPUT_SIZE;
        size_t got = zip_read(source->book, dest ? dest + done : NULL, amount);
        done += got;
        if (got != amount) break;
    }
    return done;
}

epub_result_t epub_read_jpeg_page(epub_t *book, const char *path, epub_raster_t format,
                                  pjpg_crop image, pjpg_tile_fn tile,
                                  epub_image_continue_fn keep_reading, void *output) {
    if (book->error != EPUB_OK) return book->error;
    if (format != EPUB_RASTER_BASELINE && format != EPUB_RASTER_BASELINE_GRAY) return EPUB_UNSUPPORTED;
    const zip_position_t chapter = zip_position(book);
    uint32_t size;
    bool slice;
    epub_result_t result = EPUB_BAD;
    if (open_image(book, path, chapter, &size, &slice)) {
        page_jpeg_source_t source = {book, keep_reading, output};
        pjpg_info info;
        const pjpg_status status = format == EPUB_RASTER_BASELINE ?
            epub_baseline_decode(page_jpeg_read, &source, &image, tile, output, &info, NULL) :
            epub_gray_baseline(page_jpeg_read, &source, &image, tile, output, &info, NULL);
        if (status == PJPG_OK) result = EPUB_OK;
        else if (status == PJPG_ABORTED) result = EPUB_MEMORY;
        else if (status == PJPG_UNSUPPORTED) result = EPUB_UNSUPPORTED;
    }
    if (book->error != EPUB_OK) result = book->error;
    return zip_restore(book, chapter, result);
}

epub_result_t epub_stage_image(epub_t *book, const char *path, int staging_fd,
                              uint32_t limit, uint32_t *length) {
    *length = 0;
    if (book->error != EPUB_OK) return book->error;
    const zip_position_t chapter = zip_position(book);
    epub_result_t result = EPUB_OK;
    uint32_t size;
    bool is_slice;
    if (!open_image(book, path, chapter, &size, &is_slice)) result = book->error;
    else if (size > limit) result = EPUB_UNSUPPORTED;
    else {
        // Batch compressed-member output before switching the SD bus to writes.
        enum { STAGE_BATCH = 16 * 1024 };
        uint8_t *bytes = malloc(STAGE_BATCH);
        uint32_t left = size;
        if (!bytes) result = EPUB_MEMORY;
        while (left && result == EPUB_OK) {
            size_t n = left < STAGE_BATCH ? left : STAGE_BATCH;
            if (zip_read(book, bytes, n) != n)
                result = book->error == EPUB_OK ? EPUB_BAD : book->error;
            else if (write(staging_fd, bytes, n) != (ssize_t)n)
                result = EPUB_IO;
            left -= n;
        }
        // Check the end of the stream even when the final data filled a buffer.
        if (result == EPUB_OK) {
            if (!is_slice && (zip_read(book, bytes, 1) || !book->done))
                result = EPUB_BAD;
            else if (book->error != EPUB_OK) result = book->error;
            else *length = size;
        }
        free(bytes);
    }
    return zip_restore(book, chapter, result);
}

static bool package_location(epub_t *book) {
    if (!start_path(book, "META-INF/container.xml")) return false;
    tag_t tag;
    bool found = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag) || found || tag.closing ||
            strcmp(tag.name, "rootfile")) continue;
        char path[PATH_CAP];
        if (attribute(&tag, "full-path", path, sizeof(path)))
            found = resolve("", path, book->package);
    }
    return found && book->error == EPUB_OK;
}

static void read_title(epub_t *book) {
    unsigned len = 0;
    bool space = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c == '<') {
            book->pushed = c;
            break;
        }
        uint32_t cp = text_scalar(book, c);
        if (cp <= ' ' || cp == 0xa0) {
            space = len > 0;
            continue;
        }
        char buf[4];
        unsigned n = epub_encode(cp, buf);
        if (len + n + space >= sizeof(book->title)) continue;
        if (space) book->title[len++] = ' ';
        space = false;
        memcpy(book->title + len, buf, n);
        len += n;
    }
    book->title[len] = 0;
}

static bool primary_item(const tag_t *tag) {
    char linear[8];
    return !tag->closing && !strcmp(tag->name, "itemref") &&
           !(attribute(tag, "linear", linear, sizeof(linear)) && !strcmp(linear, "no"));
}

static bool read_package(epub_t *book) {
    if (!start_path(book, book->package)) return false;
    tag_t tag;
    bool spine = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag)) continue;
        if (!strcmp(tag.name, "spine")) spine = !tag.closing && !tag.empty;
        else if (spine && primary_item(&tag)) book->chapters++;
        else if (!tag.closing && !tag.empty && !book->title[0] && !strcmp(tag.name, "title"))
            read_title(book);
    }
    return book->chapters && book->error == EPUB_OK;
}

epub_t *epub_open(FILE *file, epub_result_t *result) {
    epub_t *book = calloc(1, sizeof(*book));
    if (!book) {
        *result = EPUB_MEMORY;
        return NULL;
    }
    book->file = file;
    if (!zip_directory(book) || !package_location(book) || !read_package(book)) {
        *result = book->error == EPUB_OK ? EPUB_BAD : book->error;
        epub_close(book);
        return NULL;
    }
    *result = EPUB_OK;
    return book;
}

void epub_close(epub_t *book) {
    if (!book) return;
#ifndef ESP_PLATFORM
    if (book->inflate_live) inflateEnd(&book->inflate);
#endif
    epub_css_clear(&book->css);
    free(book);
}

const char *epub_title(const epub_t *book) { return book->title; }
const char *epub_image_path(const epub_t *book) { return book->image; }
unsigned epub_chapter_count(const epub_t *book) { return book->chapters; }
epub_result_t epub_result(const epub_t *book) { return book->error; }

epub_result_t epub_seek_chapter(epub_t *book, unsigned chapter) {
    epub_css_clear(&book->css);
    book->error = EPUB_OK;
    if (chapter >= book->chapters || !start_path(book, book->package)) goto bad;
    tag_t tag;
    char id[ID_CAP];
    bool spine = false, found = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag)) continue;
        if (!strcmp(tag.name, "spine")) spine = !tag.closing && !tag.empty;
        else if (spine && primary_item(&tag) && chapter-- == 0) {
            found = attribute(&tag, "idref", id, sizeof(id));
            break;
        }
    }
    if (!found || !start_path(book, book->package)) goto bad;
    bool manifest = false;
    for (int c; (c = byte(book)) >= 0;) {
        if (c != '<' || !read_tag(book, &tag)) continue;
        if (!strcmp(tag.name, "manifest")) manifest = !tag.closing && !tag.empty;
        if (!manifest || tag.closing || strcmp(tag.name, "item")) continue;
        char value[ID_CAP];
        if (!attribute(&tag, "id", value, sizeof(value)) || strcmp(value, id)) continue;
        if (!attribute(&tag, "media-type", value, sizeof(value)) ||
            (strcmp(value, "application/xhtml+xml") && strcmp(value, "text/html"))) {
            fail(book, EPUB_UNSUPPORTED);
            return book->error;
        }
        char href[PATH_CAP];
        if (!attribute(&tag, "href", href, sizeof(href)) ||
            !resolve(book->package, href, book->chapter) || !start_path(book, book->chapter)) goto bad;
        book->text = (xhtml_state_t){.at_line_start = true};
        return EPUB_OK;
    }
bad:
    fail(book, EPUB_BAD);
    return book->error;
}

static bool paragraph(const char *name) {
    static const char *const blocks[] = {
        "p", "br", "div", "section", "article", "blockquote", "li", "tr", "hr",
        "h1", "h2", "h3", "h4", "h5", "h6"
    };
    for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
        if (!strcmp(name, blocks[i])) return true;
    return false;
}

static void css_element(epub_t *book, const tag_t *tag) {
    static const char *const void_tags[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input", "link",
        "meta", "param", "source", "track", "wbr"
    };
    if (tag->empty) return;
    for (unsigned i = 0; i < sizeof(void_tags) / sizeof(void_tags[0]); i++)
        if (!strcmp(tag->name, void_tags[i])) return;
    if (tag->closing) {
        epub_css_close(&book->text.styles, tag->name);
        return;
    }
    const bool block = paragraph(tag->name) || !strcmp(tag->name, "body") ||
                       !strcmp(tag->name, "pre") || !strcmp(tag->name, "ul") ||
                       !strcmp(tag->name, "ol") || !strcmp(tag->name, "figure") ||
                       !strcmp(tag->name, "figcaption") || !strcmp(tag->name, "table") ||
                       !strcmp(tag->name, "td") || !strcmp(tag->name, "th") ||
                       !strcmp(tag->name, "dd") || !strcmp(tag->name, "dt");
    char id[ID_CAP], classes[TAG_CAP], style[TAG_CAP];
    if (!attribute(tag, "id", id, sizeof(id))) *id = 0;
    if (!attribute(tag, "class", classes, sizeof(classes))) *classes = 0;
    if (!block || !attribute(tag, "style", style, sizeof(style))) *style = 0;
    epub_css_open(&book->css, &book->text.styles, tag->name, id, classes, style, block);
}

static uint32_t emit(epub_t *book, uint32_t cp, bool literal, bool *style) {
    book->text.emitted = true;
    book->text.at_line_start = cp == '\n' || cp == EPUB_IMAGE;
    if (style) *style = literal;
    return cp;
}

static bool image_tag(epub_t *book, const tag_t *tag) {
    if (tag->closing || book->text.pre) return false;
    char href[PATH_CAP];
    if (book->text.svg_depth && !strcmp(tag->name, "image")) {
        if (!attribute(tag, "href", href, sizeof(href)) &&
            !attribute(tag, "xlink:href", href, sizeof(href))) return false;
    } else if (book->text.svg_depth || strcmp(tag->name, "img") ||
               !attribute(tag, "src", href, sizeof(href))) return false;
    return resolve(book->chapter, href, book->image) && image_format(book->image) != EPUB_RASTER_NONE;
}

static uint32_t emit_image(epub_t *book, bool *literal) {
    xhtml_state_t *text = &book->text;
    text->space = text->newline = false;
    if (text->emitted && !text->at_line_start) {
        text->pending = EPUB_IMAGE;
        text->pending_literal = false;
        return emit(book, '\n', false, literal);
    }
    return emit(book, EPUB_IMAGE, false, literal);
}

static bool svg_shape(const tag_t *tag) {
    return !tag->closing && (!strcmp(tag->name, "path") || !strcmp(tag->name, "rect") ||
           !strcmp(tag->name, "circle") || !strcmp(tag->name, "ellipse") ||
           !strcmp(tag->name, "line") || !strcmp(tag->name, "polyline") ||
           !strcmp(tag->name, "polygon"));
}

uint32_t epub_next(epub_t *book, bool *literal) {
    xhtml_state_t *text = &book->text;
    if (literal) *literal = false;
    if (text->pending) {
        uint32_t cp = text->pending;
        text->pending = 0;
        return emit(book, cp, text->pending_literal, literal);
    }
    for (int c; (c = byte(book)) >= 0;) {
        uint32_t cp;
        if (c == '<') {
            uint32_t tag_start = (uint32_t)(book->produced - (book->out_end - book->out_pos) - 1);
            tag_t tag;
            if (!read_tag(book, &tag)) continue;
            if (!strcmp(tag.name, "head")) {
                text->head = !tag.closing && !tag.empty;
                text->head_hidden = false;
                continue;
            }
            if (!strcmp(tag.name, "body")) {
                text->body = !tag.closing && !tag.empty;
                css_element(book, &tag);
                continue;
            }
            if (!text->body) {
                if (text->head) {
                    if (!strcmp(tag.name, "style") || !strcmp(tag.name, "script"))
                        text->head_hidden = !tag.closing && !tag.empty;
                    else if (!text->head_hidden) css_link(book, &tag);
                }
                continue;
            }
            if (!strcmp(tag.name, "style") || !strcmp(tag.name, "script") ||
                !strcmp(tag.name, "rt") || !strcmp(tag.name, "rp")) {
                if (tag.closing) {
                    if (text->hidden) text->hidden--;
                } else if (!tag.empty) text->hidden++;
                continue;
            }
            if (text->hidden) continue;
            if (!strcmp(tag.name, "svg")) {
                if (tag.closing) {
                    if (text->svg_depth && !--text->svg_depth && text->svg_shape && !text->svg_raster && !text->pre) {
                        size_t end = book->produced - (book->out_end - book->out_pos);
                        snprintf(book->image, sizeof(book->image), "%c%lu:%lu", INLINE_SVG_PREFIX,
                                 (unsigned long)text->svg_start, (unsigned long)(end - text->svg_start));
                        return emit_image(book, literal);
                    }
                } else if (!tag.empty) {
                    if (!text->svg_depth) {
                        text->svg_start = tag_start;
                        text->svg_shape = text->svg_raster = false;
                    }
                    text->svg_depth++;
                }
                continue;
            }
            if (image_tag(book, &tag)) {
                if (text->svg_depth) text->svg_raster = true;
                return emit_image(book, literal);
            }
            if (text->svg_depth) {
                if (!text->svg_shape) text->svg_shape = svg_shape(&tag);
                continue;
            }
            css_element(book, &tag);
            if (!strcmp(tag.name, "figcaption")) {
                if (tag.closing) {
                    if (text->caption_depth) text->caption_depth--;
                } else if (!tag.empty) text->caption_depth++;
                continue;
            }
            if (!strcmp(tag.name, "pre")) {
                if (text->emitted && !text->at_line_start) text->newline = true;
                text->pre = text->pre_first = !tag.closing && !tag.empty;
                text->space = false;
                continue;
            }
            if (!text->pre || strcmp(tag.name, "br") || tag.closing) {
                if (!text->pre && paragraph(tag.name) && text->emitted && !text->at_line_start)
                    text->newline = true;
                continue;
            }
            // A line break element in a code block is literal, even on a blank line.
            text->pre_first = false;
            cp = '\n';
        } else {
            if (!text->body || text->hidden || text->svg_depth) continue;
            if (text->pre && c == '\r') {
                int after = byte(book);
                if (after != '\n') book->pushed = after;
                c = '\n';
            }
            cp = text_scalar(book, c);
        }
        if (text->pre) {
            if (text->pre_first) {
                text->pre_first = false;
                if (cp == '\n') continue;  // XHTML's optional opening newline.
            }
            if (cp == '\r') cp = '\n';
            if (cp == 0xa0) cp = ' ';
            if (cp < ' ' && cp != '\n' && cp != '\t') continue;
        } else if (cp <= ' ' || cp == 0xa0) {
            text->space = text->emitted && !text->at_line_start;
            continue;
        }
        if (text->space || text->newline) {
            text->pending = cp;
            text->pending_literal = text->pre;
            cp = text->newline ? '\n' : ' ';
            text->space = text->newline = false;
            return emit(book, cp, false, literal);
        }
        return emit(book, cp, text->pre, literal);
    }
    return 0;
}

bool epub_in_caption(const epub_t *book) {
    return book->text.caption_depth != 0;
}

epub_text_layout_t epub_text_layout(const epub_t *book) {
    return epub_css_layout(&book->text.styles);
}

void epub_visit_caption(epub_t *book, uint32_t first, epub_caption_fn visit, void *context) {
    if (!epub_in_caption(book) || book->error != EPUB_OK) return;
    const xhtml_state_t saved_text = book->text;
    const zip_position_t saved_zip = zip_position(book);
    char saved_image[sizeof(book->image)];
    memcpy(saved_image, book->image, sizeof(saved_image));
    uint32_t cp = first;
    while (cp && cp != EPUB_IMAGE && epub_in_caption(book) && visit(context, cp))
        cp = epub_next(book, NULL);
    const epub_result_t result = book->error;
    zip_restore(book, saved_zip, result);
    if (result == EPUB_IO) fail(book, result);
    book->text = saved_text;
    memcpy(book->image, saved_image, sizeof(book->image));
}
