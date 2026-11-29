#pragma once

#include "keymap.h"

void epub_reader_open(void);
void epub_reader_close(void);
bool epub_reader_key(const keystroke_t *key);
bool epub_reader_dirty(void);
void epub_reader_draw(void);
