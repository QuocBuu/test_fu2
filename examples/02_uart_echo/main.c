/**
 * @file main.c
 * @brief UART0 echo and idle heartbeat.
 */
#include "board.h"
#include "console/neon_console.h"
#include "uart/neon_uart.h"

int main(void) {
    board_init("02_uart_echo");
    neon_uart_handle_t *uart = neon_console_get_uart();
    if (!board_check(uart != NULL, "UART0 echo ready, 19200 8N1")) { return 0; }
    uint32_t last = SysTick->VAL, idle = 0U, counter = 0U;
    for (;;) {
        uint32_t now = SysTick->VAL;
        idle += (last - now) & 0x00FFFFFFU;
        last = now;
        uint32_t key = 0U;
        neon_status_t status = neon_uart_try_receive(uart, &key);
        if (status == NEON_OK) {
            idle = 0U;
            if (neon_uart_transmit(uart, (const uint8_t *)&key, 1U, 100000U) != NEON_OK) {
                board_check(0U, "UART0 echo transmit");
            }
        } else if (status != NEON_TIMEOUT) {
            board_check(0U, "UART0 receive");
            neon_uart_clear_error(uart);
        }
        if (idle >= (SystemCoreClock / 1000U) * 5000U) {
            printf("\n[PASS] alive %lu (5 s without a key)\n", (unsigned long)++counter);
            idle = 0U;
        }
    }
}
