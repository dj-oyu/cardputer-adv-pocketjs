#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    EPUB_ALIGN_LEFT, EPUB_ALIGN_CENTER, EPUB_ALIGN_RIGHT
} epub_align_t;

typedef struct {
    uint8_t left, right;
    epub_align_t align;
} epub_text_layout_t;

typedef struct epub_css_rule epub_css_rule_t;
typedef struct {
    epub_css_rule_t *rules;
    unsigned count, capacity;
} epub_css_t;

enum { EPUB_CSS_DEPTH = 16, EPUB_CSS_CLASSES = 6, EPUB_CSS_INSET = 72 };

typedef struct {
    uint32_t tag, id, classes[EPUB_CSS_CLASSES];
    epub_text_layout_t layout;
} epub_css_node_t;

typedef struct {
    epub_css_node_t nodes[EPUB_CSS_DEPTH];
    unsigned depth, overflow;
} epub_css_stack_t;

void epub_css_clear(epub_css_t *css);
void epub_css_sheet(epub_css_t *css, char *source);
void epub_css_open(const epub_css_t *css, epub_css_stack_t *stack, const char *tag,
                   const char *id, const char *classes, char *style, bool block);
void epub_css_close(epub_css_stack_t *stack, const char *tag);
epub_text_layout_t epub_css_layout(const epub_css_stack_t *stack);
