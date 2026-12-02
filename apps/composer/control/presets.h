#ifndef COMPOSER_PRESETS_H
#define COMPOSER_PRESETS_H
#include <stdint.h>
typedef struct { const unsigned char *data; uint32_t len; const char *name; } composer_preset_t;
extern const composer_preset_t composer_presets[16];
#endif
