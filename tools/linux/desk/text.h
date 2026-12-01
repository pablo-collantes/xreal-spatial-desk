// Text for the glasses: Pango markup drawn with Cairo into premultiplied BGRA pixels, on a dark
// rounded box so it reads over anything.
#pragma once
#include <stdint.h>

typedef struct {
    uint8_t *bgra; // premultiplied, rows top to bottom (Cairo's ARGB32 in memory)
    int w, h;
} TextImage;

/** [markup] in [px]-pixel type, wrapped at [wrap] pixels (0: one line per line); 0 on success. */
int text_render(const char *markup, float px, int wrap, TextImage *out);
void text_free(TextImage *t);
