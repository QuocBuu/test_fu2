/**
 * @file main.c
 * @brief Relay contact bring-up.
 */
#include "board.h"

int main(void) {
    board_init("03_relay");
    board_output(PIN_RELAY, 0U);
    printf("Measure the contacts; these are expected states, not feedback.\n");
    for (;;) {
        board_write(PIN_RELAY, 1U);
        printf("[RELAY] ON 2 s: COM-NO closed, COM-NC open; D14 on\n");
        board_delay_ms(2000U);
        board_write(PIN_RELAY, 0U);
        printf("[RELAY] OFF 2 s: COM-NC closed, COM-NO open; D14 off\n");
        board_delay_ms(2000U);
    }
}
