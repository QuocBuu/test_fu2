/**
 * @file text.h
 * @brief Bounded text buffer with one character per uint32_t.
 */
#ifndef TEXT_H
#define TEXT_H
#include <stdint.h>

typedef struct {
    uint32_t *data;
    uint32_t count, capacity;
} text_t;

void text_char(text_t *text, uint32_t c);
void text_str(text_t *text, const char *s);
void text_num(text_t *text, uint32_t value);
/** Append characters as a quoted JSON string; bytes above 126 and controls become \\u00XX. */
void text_json(text_t *text, const uint32_t *data, uint32_t count);
/** Return the index after the first match of s at or after from, or 0. */
uint32_t text_find(const uint32_t *data, uint32_t count, uint32_t from, const char *s);
#endif
