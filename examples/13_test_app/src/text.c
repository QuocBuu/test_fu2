/**
 * @file text.c
 * @brief Bounded text buffer with one character per uint32_t.
 */
#include "text.h"

void text_char(text_t *text, uint32_t c) {
    if (text->count < text->capacity) { text->data[text->count++] = c & 0xFFU; }
}

void text_str(text_t *text, const char *s) {
    while (*s != '\0') { text_char(text, (uint32_t)(unsigned char)*s++); }
}

void text_num(text_t *text, uint32_t value) {
    uint32_t digits[10], count = 0U;
    do {
        digits[count++] = '0' + value % 10U;
        value /= 10U;
    } while (value != 0U);
    while (count != 0U) { text_char(text, digits[--count]); }
}

void text_json(text_t *text, const uint32_t *data, uint32_t count) {
    const char *hex = "0123456789abcdef";
    text_char(text, '"');
    for (uint32_t i = 0U; i < count; ++i) {
        uint32_t c = data[i] & 0xFFU;
        if (c < 32U || c > 126U || c == '"' || c == '\\') {
            text_str(text, "\\u00");
            text_char(text, (uint32_t)hex[c >> 4]);
            text_char(text, (uint32_t)hex[c & 15U]);
        } else {
            text_char(text, c);
        }
    }
    text_char(text, '"');
}

uint32_t text_find(const uint32_t *data, uint32_t count, uint32_t from, const char *s) {
    for (uint32_t i = from; i < count; ++i) {
        uint32_t j = 0U;
        while (s[j] != '\0' && i + j < count && data[i + j] == (uint32_t)(unsigned char)s[j]) { ++j; }
        if (s[j] == '\0') { return i + j; }
    }
    return 0U;
}
