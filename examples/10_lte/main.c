/**
 * @file main.c
 * @brief N723 AT, SIM and network bring-up.
 */
#include "board.h"
#include "uart/neon_uart.h"

#define REPLY_WORDS 1024U

static neon_uart_handle_t uart;
static uint32_t reply[REPLY_WORDS], reply_count;
static uint32_t last_tick, remainder, elapsed_ms;

static uint32_t milliseconds(void) {
    uint32_t now = SysTick->VAL;
    remainder += (last_tick - now) & 0x00FFFFFFU;
    last_tick = now;
    uint32_t ticks_per_ms = SystemCoreClock / 1000U;
    elapsed_ms += remainder / ticks_per_ms;
    remainder %= ticks_per_ms;
    return elapsed_ms;
}

static uint32_t has_line(const char *text) {
    for (uint32_t i = 0U; i < reply_count; ++i) {
        if (i != 0U && reply[i - 1U] != '\n') { continue; }
        uint32_t j = 0U;
        while (text[j] != '\0' && i + j < reply_count && reply[i + j] == (uint32_t)text[j]) { ++j; }
        if (text[j] == '\0' && i + j < reply_count &&
            (reply[i + j] == '\r' || reply[i + j] == '\n')) { return 1U; }
    }
    return 0U;
}

static uint32_t has_prefix(const char *text) {
    for (uint32_t i = 0U; i < reply_count; ++i) {
        if (i != 0U && reply[i - 1U] != '\n') { continue; }
        uint32_t j = 0U;
        while (text[j] != '\0' && i + j < reply_count && reply[i + j] == (uint32_t)text[j]) { ++j; }
        if (text[j] == '\0') { return 1U; }
    }
    return 0U;
}

static uint32_t command(const char *text, uint32_t timeout_ms) {
    uint32_t byte = 0U;
    for (uint32_t i = 0U; i < 128U; ++i) {
        if (neon_uart_try_receive(&uart, &byte) != NEON_OK) { break; }
    }
    reply_count = 0U;
    uint32_t io_ok = 1U, overflow = 0U, terminal = 0U;
    uint32_t start = milliseconds(), last_rx = start;
    for (uint32_t i = 0U; text[i] != '\0'; ++i) {
        byte = (uint32_t)text[i];
        if (neon_uart_transmit(&uart, (const uint8_t *)&byte, 1U, 100000U) != NEON_OK) { io_ok = 0U; break; }
    }
    byte = '\r';
    if (neon_uart_transmit(&uart, (const uint8_t *)&byte, 1U, 100000U) != NEON_OK) { io_ok = 0U; }
    while (milliseconds() - start < timeout_ms) {
        neon_status_t status = neon_uart_try_receive(&uart, &byte);
        if (status == NEON_OK) {
            if (reply_count < REPLY_WORDS) { reply[reply_count++] = byte & 0xFFU; }
            else { overflow = 1U; }
            last_rx = milliseconds();
            if ((byte & 0xFFU) == '\n') {
                terminal = has_line("OK") || has_line("ERROR") ||
                           has_prefix("+CME ERROR:") || has_prefix("+CMS ERROR:");
            }
        } else if (status != NEON_TIMEOUT) {
            io_ok = 0U;
            neon_uart_clear_error(&uart);
        }
        if (terminal != 0U && milliseconds() - last_rx >= 30U) { break; }
    }
    printf("[AT] %s\n", text);
    for (uint32_t i = 0U; i < reply_count; ++i) {
        printf("%c", (int)reply[i]);
        (void)milliseconds();
    }
    printf("\n");
    if (terminal == 0U) { board_check(0U, "AT reply timeout/incomplete"); }
    if (overflow != 0U || io_ok == 0U) { board_check(0U, "AT buffer overflow or UART error"); }
    (void)milliseconds();
    return io_ok != 0U && overflow == 0U && terminal != 0U && has_line("OK");
}

static uint32_t try_at(uint32_t duration_ms, uint32_t *heard) {
    uint32_t start = milliseconds();
    while (milliseconds() - start < duration_ms) {
        uint32_t used = milliseconds() - start;
        if (used >= duration_ms) { break; }
        uint32_t remaining = duration_ms - used;
        uint32_t window = remaining < 1000U ? remaining : 1000U;
        uint32_t ok = command("AT", window);
        *heard |= reply_count != 0U;
        if (ok != 0U) { return 1U; }
    }
    return 0U;
}

static void pause_ms(uint32_t duration_ms) {
    uint32_t start = milliseconds();
    while (milliseconds() - start < duration_ms) { board_delay_ms(1U); }
}

int main(void) {
    board_init("10_lte");
    neon_uart_config_t config;
    neon_uart_get_default_config(&config);
    config.baud_rate = 115200U;
    config.fifo_state = NEON_UART_FIFO_ENABLE;
    if (!board_check(neon_uart_init(&uart, NEON_UART1) == NEON_OK &&
                     neon_uart_set_config(&uart, &config) == NEON_OK, "UART1 PC2/PC3 115200 8N1")) { return 0; }
    last_tick = SysTick->VAL;
    printf("Trying AT for 3 s; modem may already be on. PB7 RESERVED is unused.\n");
    uint32_t heard = 0U;
    uint32_t modem_ok = try_at(3000U, &heard);
    if (modem_ok == 0U && heard == 0U) {
        printf("Silent modem: PWRKEY high 1 s, then AT for up to 20 s.\n");
        /* The 1 s pulse is an assumption: check the N723 hardware guide. */
        board_write(PIN_LTE_PWRKEY, 1U);
        pause_ms(1000U);
        board_write(PIN_LTE_PWRKEY, 0U);
        modem_ok = try_at(20000U, &heard);
    }
    if (!board_check(modem_ok, "N723 modem: AT answers OK")) { return 0; }
    board_check(command("ATE0", 2000U), "ATE0");
    board_check(command("ATI", 2000U), "ATI");
    uint32_t sim_ok = command("AT+CPIN?", 5000U);
    board_check(sim_ok && has_line("+CPIN: READY"), "SIM: +CPIN: READY");
    board_check(command("AT+CSQ", 2000U), "CSQ query");
    board_check(command("AT+CREG?", 2000U), "CREG query");
    board_check(command("AT+CGREG?", 2000U), "CGREG query");
    uint32_t last_poll = milliseconds();
    for (;;) {
        if (milliseconds() - last_poll >= 10000U) {
            last_poll = milliseconds();
            board_check(command("AT+CSQ", 2000U), "CSQ query");
            board_check(command("AT+CREG?", 2000U), "CREG query");
        }
        board_delay_ms(1U);
    }
}
