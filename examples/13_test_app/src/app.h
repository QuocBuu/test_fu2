/**
 * @file app.h
 * @brief Module tests, live measurements and the supervision mode of the test app.
 */
#ifndef APP_H
#define APP_H
#include <stdint.h>
#include "text.h"

void app_init(void);
void app_poll(void);
/** Run "c=<command>&i=<index>&v=<value>&s=<url-encoded text>"; returns 1 when done,
 *  0 when it is not valid, 2 when a test or supervision forbids it now. */
uint32_t app_command(const uint32_t *data, uint32_t count);
void app_state_json(text_t *text);
void app_summary_json(text_t *text);
#endif
