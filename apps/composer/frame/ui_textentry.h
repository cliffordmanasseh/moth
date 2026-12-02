#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ui_mode.h"

/* Reusable full-grid QWERTY text entry overlay.
 *
 * FAT32 driver (sdk/libplay/src/fat32.c) supports 8.3 filenames only (no LFN),
 * so UI_TEXT_CHARSET_83 enforces uppercase A-Z 0-9 _ - and max_len <= 8.
 * UI_TEXT_CHARSET_LABEL supports A-Z a-z 0-9 space _ - . + ! up to 24 chars.
 */

#define UI_TEXTENTRY_MAX 24

typedef enum {
    UI_TEXT_CHARSET_83 = 0,
    UI_TEXT_CHARSET_LABEL
} ui_textentry_charset_t;

typedef int (*ui_textentry_exists_fn)(void *user, const char *text);
typedef void (*ui_textentry_done_fn)(void *user, bool accepted, const char *text);

void ui_textentry_open(const char *title, const char *initial, int max_len,
                       ui_textentry_charset_t charset,
                       ui_textentry_done_fn on_done, void *user);
void ui_textentry_set_validator(ui_textentry_exists_fn exists_fn,
                                void *exists_user, const char *suffix);
bool ui_textentry_active(void);
void ui_textentry_close(void);

void ui_textentry_pad(ui_ctx_t *c, int row, int col, int vel, bool down);
void ui_textentry_button(ui_ctx_t *c, int btn, bool down);
void ui_textentry_encoder(ui_ctx_t *c, int delta);
void ui_textentry_draw(ui_ctx_t *c);
void ui_textentry_leds(ui_ctx_t *c, uint8_t led[8][16]);

const char *ui_textentry_text(void);
int ui_textentry_cursor(void);
void ui_textentry_key_at(int row, int col, char *out, size_t cap);
