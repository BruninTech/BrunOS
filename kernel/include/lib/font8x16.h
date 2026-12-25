#ifndef BRUNOS_LIB_FONT8X16_H
#define BRUNOS_LIB_FONT8X16_H

#include <stdint.h>

#define FONT_WIDTH  8
#define FONT_HEIGHT 16

const uint8_t *font8x16_glyph(char c);

#endif
