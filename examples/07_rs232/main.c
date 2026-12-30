/**
 * @file main.c
 * @brief UART2 RS-232 loopback, one byte at a time.
 */
#include "board.h"
#include "uart/neon_uart.h"

static neon_uart_handle_t uart;

static uint32_t loopback(void) {
    uint32_t ok = 1U, stale = 0U;
    /* Drop noise from plugging the jumper; one leftover byte would shift every comparison. */
    for (uint32_t i = 0U; i < 64U && neon_uart_try_receive(&uart, &stale) == NEON_OK; ++i) {
    }
    for (uint32_t i = 0U; i < 32U; ++i) {
        uint32_t tx = (i * 37U + 0x55U) & 0xFFU, rx = 0U;
        neon_status_t sent = neon_uart_transmit(&uart, (const uint8_t *)&tx, 1U, 100000U);
        neon_status_t received = neon_uart_receive(&uart, (uint8_t *)&rx, 1U, 100000U);
        if (sent != NEON_OK || received != NEON_OK || (rx & 0xFFU) != tx) { ok = 0U; }
    }
    neon_uart_clear_error(&uart);
    return ok;
}

int main(void) {
    board_init("07_rs232");
    neon_uart_config_t config;
    neon_uart_get_default_config(&config);
    config.baud_rate = 9600U;
    if (!board_check(neon_uart_init(&uart, NEON_UART2) == NEON_OK &&
                     neon_uart_set_config(&uart, &config) == NEON_OK, "UART2 9600 8N1 PA2/PA3 (JTAG shared)")) {
        return 0;
    }
    printf("Connect J8 pins 7-8 for RS-232 loopback.\n");
    for (;;) {
        board_check(loopback(), "RS-232 32-byte loopback");
        board_delay_ms(2000U);
    }
}
