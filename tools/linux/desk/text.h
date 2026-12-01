// Text for the glasses: Pango markup drawn with Cairo into premultiplied BGRA pixels, on a dark
// rounded box so it reads over anything (or on nothing, for a panel that has its own background).
#pragma once
#include <stdint.h>

typedef struct {
    uint8_t *bgra; // premultiplied, rows top to bottom (Cairo's ARGB32 in memory)
    int w, h;
} TextImage;

/** [markup] in [px]-pixel type, wrapped at [wrap] pixels (0: one line per line), on its box if
 * [box]; 0 on success. */
int text_render(const char *markup, float px, int wrap, int box, TextImage *out);
void text_free(TextImage *t);
