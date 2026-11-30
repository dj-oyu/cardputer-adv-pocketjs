#include "epub_css.h"

#include <assert.h>
#include <stdio.h>

static void open_element(const epub_css_t *css, epub_css_stack_t *stack,
                         const char *tag, const char *id, const char *classes) {
    char empty[] = "";
    epub_css_open(css, stack, tag, id, classes, empty, true);
}

static void check(const epub_css_stack_t *stack, unsigned left, unsigned right, epub_align_t align) {
    epub_text_layout_t layout = epub_css_layout(stack);
    assert(layout.left == left && layout.right == right && layout.align == align);
}

int main(void) {
    epub_css_t css = {0};
    epub_css_stack_t stack = {0};
    char sheet[] =
        "/* body margin */ body { margin: 0 5pt }"
        "ul, ol { padding-left: 15px }"
        "li.note { margin: 1em 0 2em 25px; text-align: justify }"
        "li.note.first { margin-left: 10px; text-align: center }"
        ".quote > p { margin-left: 3px }"
        ".quote p { padding: 0 0.5em }"
        "p#credit { text-align: right !important }"
        "p:hover { margin: 60px }"
        "@media print { p { margin: 90px } }"
        ".quote p.with-string { background: url('x;y}'); padding-left: 4px }";
    epub_css_sheet(&css, sheet);

    open_element(&css, &stack, "body", "", "");
    check(&stack, 7, 7, EPUB_ALIGN_LEFT);
    open_element(&css, &stack, "ul", "", "");
    check(&stack, 22, 7, EPUB_ALIGN_LEFT);
    open_element(&css, &stack, "li", "", "note first");
    check(&stack, 32, 7, EPUB_ALIGN_CENTER);
    epub_css_close(&stack, "ul");
    check(&stack, 7, 7, EPUB_ALIGN_LEFT);

    open_element(&css, &stack, "blockquote", "", "quote");
    check(&stack, 19, 7, EPUB_ALIGN_LEFT);
    char inline_style[] = "margin: 0 2px 0 8px; padding-left: 0; text-align: center";
    epub_css_open(&css, &stack, "p", "credit", "", inline_style, true);
    check(&stack, 27, 15, EPUB_ALIGN_RIGHT);
    epub_css_close(&stack, "p");
    open_element(&css, &stack, "div", "", "");
    open_element(&css, &stack, "p", "", "with-string");
    check(&stack, 23, 13, EPUB_ALIGN_LEFT);

    epub_css_close(&stack, "body");
    check(&stack, 0, 0, EPUB_ALIGN_LEFT);
    epub_css_clear(&css);
    puts("EPUB CSS cascade, inheritance, and box insets passed");
    return 0;
}
