#include "epub_css.h"

#include <ctype.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    ALIGN, MARGIN_LEFT, MARGIN_RIGHT, PADDING_LEFT, PADDING_RIGHT, PROPERTY_COUNT,
    MAX_RULES = 64, MAX_SELECTOR_PARTS = 4, MAX_PART_CLASSES = 3, EM_PIXELS = 12,
    INLINE_PRIORITY = 8192, IMPORTANT_PRIORITY = 16384
};

typedef struct {
    uint8_t values[PROPERTY_COUNT], present, important;
} declarations_t;

typedef struct {
    uint32_t tag, id, classes[MAX_PART_CLASSES];
    unsigned direct : 1;
} selector_part_t;

struct epub_css_rule {
    selector_part_t parts[MAX_SELECTOR_PARTS];
    declarations_t declarations;
    uint16_t specificity;
    uint8_t count;
};

static const char *space(const char *p) {
    while (isspace((unsigned char)*p)) p++;
    return p;
}

static bool word_is(const char *p, size_t n, const char *word) {
    for (size_t i = 0; i < n; i++)
        if (!word[i] || tolower((unsigned char)p[i]) != word[i]) return false;
    return word[n] == 0;
}

static uint32_t name_key(const char *p, const char *end) {
    uint32_t hash = 2166136261u;
    for (; p < end; p++) hash = (hash ^ (uint8_t)*p) * 16777619u;
    return hash ? hash : 1;
}

static const char *name_end(const char *p) {
    while (isalnum((unsigned char)*p) || (unsigned char)*p >= 128 || *p == '_' || *p == '-') p++;
    return p;
}

static void remove_comments(char *source) {
    char *out = source;
    int quote = 0;
    for (const char *p = source; *p; p++) {
        if (!quote && p[0] == '/' && p[1] == '*') {
            const char *end = strstr(p + 2, "*/");
            if (!end) break;
            p = end + 1;
            continue;
        }
        if (quote && *p == '\\' && p[1]) {
            *out++ = *p++;
        } else if (quote == *p) quote = 0;
        else if (!quote && (*p == '\'' || *p == '"')) quote = *p;
        *out++ = *p;
    }
    *out = 0;
}

// Delimiters inside CSS strings and functions are part of a value.
static const char *delimiter(const char *p, const char *stops) {
    int quote = 0;
    unsigned parentheses = 0;
    for (; *p; p++) {
        if (*p == '\\' && p[1]) { p++; continue; }
        if (quote) {
            if (*p == quote) quote = 0;
        } else if (*p == '\'' || *p == '"') quote = *p;
        else if (*p == '(') parentheses++;
        else if (*p == ')' && parentheses) parentheses--;
        else if (!parentheses && strchr(stops, *p)) break;
    }
    return p;
}

static bool pixels(const char *p, const char *end, bool margin, uint8_t *out) {
    if (margin && word_is(p, end - p, "auto")) { *out = 0; return true; }
    const bool negative = *p == '-';
    if (p < end && (*p == '-' || *p == '+')) p++;
    unsigned number = 0, tail = 0, place = 1;
    bool any = false;
    while (p < end && isdigit((unsigned char)*p)) {
        if (number < 1000) number = number * 10 + (*p - '0');
        any = true;
        p++;
    }
    if (p < end && *p == '.') {
        p++;
        while (p < end && isdigit((unsigned char)*p)) {
            if (place < 1000) { tail = tail * 10 + (*p - '0'); place *= 10; }
            any = true;
            p++;
        }
    }
    if (!any || (negative && !margin)) return false;
    unsigned num = 1, den = 1;
    if (word_is(p, end - p, "em") || word_is(p, end - p, "rem")) num = EM_PIXELS;
    else if (word_is(p, end - p, "pt")) { num = 4; den = 3; }
    else if (!word_is(p, end - p, "px") && (p != end || number || tail)) return false;
    unsigned scaled = negative ? 0 : ((number * place + tail) * num + den * place / 2) / (den * place);
    *out = scaled > EPUB_CSS_INSET ? EPUB_CSS_INSET : scaled;
    return true;
}

static void declaration(declarations_t *d, unsigned property, uint8_t value, bool important) {
    const unsigned mask = 1u << property;
    if (!important && (d->important & mask)) return;
    d->values[property] = value;
    d->present |= mask;
    if (important) d->important |= mask;
}

static void properties(declarations_t *d, const char *p, const char *end) {
    while ((p = space(p)) < end) {
        const char *next = delimiter(p, ";}");
        if (next > end) next = end;
        const char *key = name_end(p), *colon = space(key);
        if (key != p && colon < next && *colon == ':') {
            const char *value = space(colon + 1), *stop = next;
            while (stop > value && isspace((unsigned char)stop[-1])) stop--;
            const char *mark = memchr(value, '!', stop - value);
            const char *priority = mark ? space(mark + 1) : stop;
            const bool important = mark && priority <= stop && word_is(priority, stop - priority, "important");
            if (important) {
                stop = mark;
                while (stop > value && isspace((unsigned char)stop[-1])) stop--;
            }
            if (word_is(p, key - p, "text-align")) {
                int align = -1;
                if (word_is(value, stop - value, "center")) align = EPUB_ALIGN_CENTER;
                else if (word_is(value, stop - value, "right") || word_is(value, stop - value, "end"))
                    align = EPUB_ALIGN_RIGHT;
                else if (word_is(value, stop - value, "left") || word_is(value, stop - value, "start") ||
                         word_is(value, stop - value, "justify")) align = EPUB_ALIGN_LEFT;
                if (align >= 0) declaration(d, ALIGN, align, important);
            } else {
                static const char *const sides[] = {"margin-left", "margin-right", "padding-left", "padding-right"};
                unsigned side = MARGIN_LEFT;
                while (side <= PADDING_RIGHT && !word_is(p, key - p, sides[side - MARGIN_LEFT])) side++;
                uint8_t value_px;
                if (side <= PADDING_RIGHT) {
                    if (pixels(value, stop, side < PADDING_LEFT, &value_px))
                        declaration(d, side, value_px, important);
                } else {
                    const bool margin = word_is(p, key - p, "margin");
                    if (margin || word_is(p, key - p, "padding")) {
                        uint8_t fields[4];
                        unsigned count = 0;
                        const char *cur = value;
                        while (cur < stop && count < 4) {
                            const char *tail = cur;
                            while (tail < stop && !isspace((unsigned char)*tail)) tail++;
                            if (!pixels(cur, tail, margin, &fields[count])) break;
                            count++;
                            cur = space(tail);
                        }
                        unsigned left = margin ? MARGIN_LEFT : PADDING_LEFT;
                        if (count && cur >= stop) {
                            declaration(d, left + 1, fields[count > 1 ? 1 : 0], important);
                            declaration(d, left, fields[count == 4 ? 3 : count > 1 ? 1 : 0], important);
                        }
                    }
                }
            }
        }
        p = next < end ? next + 1 : end;
    }
}

static bool selector(epub_css_rule_t *rule, const char *p, const char *end) {
    p = space(p);
    bool child = false;
    while (p < end && rule->count < MAX_SELECTOR_PARTS) {
        selector_part_t *part = &rule->parts[rule->count];
        const char *start = p;
        part->direct = child;
        if (*p == '*') p++;
        else if (name_end(p) > p) {
            const char *tail = name_end(p);
            part->tag = name_key(p, tail);
            p = tail;
            rule->specificity++;
        }
        unsigned classes = 0;
        while (p < end && (*p == '.' || *p == '#')) {
            const char *tail = name_end(p + 1);
            if (tail == p + 1) return false;
            uint32_t hash = name_key(p + 1, tail);
            if (*p == '#') {
                if (part->id) return false;
                part->id = hash;
                rule->specificity += 256;
            } else {
                if (classes == MAX_PART_CLASSES) return false;
                part->classes[classes++] = hash;
                rule->specificity += 16;
            }
            p = tail;
        }
        if (p == start) return false;
        rule->count++;
        const char *after = p;
        p = space(p);
        if (p >= end) return true;
        child = *p == '>';
        if (child) p = space(p + 1);
        if ((!child && after == p) || p >= end) return false;
    }
    return false;
}

static void add_rule(epub_css_t *css, const epub_css_rule_t *rule) {
    if (css->count == MAX_RULES) return;
    if (css->count == css->capacity) {
        unsigned capacity = css->capacity + 8;
        void *entries = realloc(css->rules, capacity * sizeof(*rule));
        if (!entries) return;
        css->rules = entries;
        css->capacity = capacity;
    }
    css->rules[css->count++] = *rule;
}

void epub_css_sheet(epub_css_t *css, char *source) {
    remove_comments(source);
    for (const char *p = space(source); *p && css->count < MAX_RULES;) {
        const char *open = delimiter(p, "{;");
        if (!*open) break;
        if (*open == ';') { p = space(open + 1); continue; }
        unsigned depth = 1;
        const char *close = open;
        do {
            close = delimiter(close + 1, "{}");
            if (*close == '{') depth++;
            else if (*close == '}') depth--;
        } while (*close && depth);
        if (!*close) break;
        if (*p != '@') {
            declarations_t d = {0};
            properties(&d, open + 1, close);
            while (p < open && d.present) {
                const char *comma = delimiter(p, ",{");
                epub_css_rule_t rule = {.declarations = d};
                if (selector(&rule, p, comma)) add_rule(css, &rule);
                p = comma < open ? comma + 1 : open;
            }
        }
        p = space(close + 1);
    }
}

void epub_css_clear(epub_css_t *css) {
    free(css->rules);
    *css = (epub_css_t){0};
}

static bool match_part(const selector_part_t *part, const epub_css_node_t *node) {
    if ((part->tag && part->tag != node->tag) || (part->id && part->id != node->id)) return false;
    for (unsigned i = 0; i < MAX_PART_CLASSES && part->classes[i]; i++) {
        unsigned j = 0;
        while (j < EPUB_CSS_CLASSES && part->classes[i] != node->classes[j]) j++;
        if (j == EPUB_CSS_CLASSES) return false;
    }
    return true;
}

static bool matches(const selector_part_t *parts, int part, const epub_css_node_t *nodes, int at) {
    if (at < 0 || !match_part(&parts[part], &nodes[at])) return false;
    if (!part) return true;
    if (parts[part].direct) return matches(parts, part - 1, nodes, at - 1);
    for (int prev = at - 1; prev >= 0; prev--)
        if (matches(parts, part - 1, nodes, prev)) return true;
    return false;
}

static void cascade(const declarations_t *d, unsigned specificity,
                    unsigned rank[PROPERTY_COUNT], uint8_t values[PROPERTY_COUNT]) {
    for (unsigned i = 0; i < PROPERTY_COUNT; i++) {
        unsigned mask = 1u << i;
        unsigned priority = specificity + (d->important & mask ? IMPORTANT_PRIORITY : 0);
        if ((d->present & mask) && priority >= rank[i]) {
            rank[i] = priority;
            values[i] = d->values[i];
        }
    }
}

epub_text_layout_t epub_css_layout(const epub_css_stack_t *stack) {
    return stack->depth ? stack->nodes[stack->depth - 1].layout : (epub_text_layout_t){0};
}

static unsigned bounded_inset(unsigned value) {
    return value > EPUB_CSS_INSET ? EPUB_CSS_INSET : value;
}

void epub_css_open(const epub_css_t *css, epub_css_stack_t *stack, const char *tag,
                   const char *id, const char *classes, char *style, bool block) {
    if (stack->depth == EPUB_CSS_DEPTH) { stack->overflow++; return; }
    epub_text_layout_t layout = epub_css_layout(stack);
    epub_css_node_t *node = &stack->nodes[stack->depth++];
    *node = (epub_css_node_t){.tag = name_key(tag, tag + strlen(tag)), .layout = layout};
    if (*id) node->id = name_key(id, id + strlen(id));
    const char *start = space(classes);
    for (unsigned n = 0; *start && n < EPUB_CSS_CLASSES; n++) {
        const char *end = start;
        while (*end && !isspace((unsigned char)*end)) end++;
        node->classes[n] = name_key(start, end);
        start = space(end);
    }
    if (!block) return;

    unsigned rank[PROPERTY_COUNT] = {0};
    uint8_t values[PROPERTY_COUNT] = {[ALIGN] = layout.align};
    if (!strcmp(tag, "ul") || !strcmp(tag, "ol")) values[PADDING_LEFT] = EM_PIXELS;
    else if (!strcmp(tag, "blockquote")) values[MARGIN_LEFT] = EM_PIXELS;
    for (unsigned i = 0; i < css->count; i++) {
        const epub_css_rule_t *rule = &css->rules[i];
        if (matches(rule->parts, rule->count - 1, stack->nodes, stack->depth - 1))
            cascade(&rule->declarations, rule->specificity, rank, values);
    }
    if (*style) {
        declarations_t d = {0};
        remove_comments(style);
        properties(&d, style, style + strlen(style));
        cascade(&d, INLINE_PRIORITY, rank, values);
    }
    node->layout = (epub_text_layout_t){
        .left = bounded_inset(layout.left + values[MARGIN_LEFT] + values[PADDING_LEFT]),
        .right = bounded_inset(layout.right + values[MARGIN_RIGHT] + values[PADDING_RIGHT]),
        .align = values[ALIGN]
    };
}

void epub_css_close(epub_css_stack_t *stack, const char *tag) {
    if (stack->overflow) { stack->overflow--; return; }
    uint32_t key = name_key(tag, tag + strlen(tag));
    for (unsigned i = stack->depth; i; i--) {
        if (stack->nodes[i - 1].tag != key) continue;
        stack->depth = i - 1;
        break;
    }
}
