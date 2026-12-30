/**
 * @file main.c
 * @brief Polling software UART for the half-duplex RS-485 port.
 */
#include "board.h"

#define BAUD 9600U
#define TICK_MASK 0x00FFFFFFU

static uint32_t last_tick, elapsed_ticks;

static uint32_t ticks(void) {
    uint32_t now = SysTick->VAL;
    elapsed_ticks += (last_tick - now) & TICK_MASK;
    last_tick = now;
    return elapsed_ticks;
}

/* All bit positions are measured from the same start edge. */
static uint32_t bit_deadline(uint32_t start, uint32_t half_bits) {
    uint32_t divisor = 2U * BAUD;
    uint32_t deadline = (SystemCoreClock / divisor) * half_bits +
                        ((SystemCoreClock % divisor) * half_bits) / divisor;
    uint32_t polls = 1000000U;
    while (((start - SysTick->VAL) & TICK_MASK) < deadline) {
        if (polls-- == 0U) { return 0U; }
    }
    return 1U;
}

static uint32_t send_byte(uint32_t byte) {
    uint32_t start = SysTick->VAL;
    board_write(PIN_485_DI, 0U);
    for (uint32_t bit = 0U; bit < 8U; ++bit) {
        if (bit_deadline(start, 2U * (bit + 1U)) == 0U) { return 0U; }
        board_write(PIN_485_DI, (byte >> bit) & 1U);
    }
    if (bit_deadline(start, 18U) == 0U) { return 0U; }
    board_write(PIN_485_DI, 1U);
    return bit_deadline(start, 20U);
}

static uint32_t receive_byte(uint32_t *byte) {
    uint32_t start = SysTick->VAL, value = 0U;
    if (bit_deadline(start, 1U) == 0U || board_read(PIN_485_RO) != 0U) { return 0U; }
    for (uint32_t bit = 0U; bit < 8U; ++bit) {
        if (bit_deadline(start, 3U + 2U * bit) == 0U) { return 0U; }
        value |= board_read(PIN_485_RO) << bit;
    }
    if (bit_deadline(start, 19U) == 0U || board_read(PIN_485_RO) == 0U) { return 0U; }
    *byte = value;
    return 1U;
}

static void transmit_begin(void) {
    board_write(PIN_485_DI, 1U);
    board_write(PIN_485_DE, 1U);
    board_delay_ms(1U);
}

static void transmit_end(void) {
    board_write(PIN_485_DI, 1U);
    board_delay_ms(1U); /* P5 is slow; keep DE asserted after the stop bit. */
    board_write(PIN_485_DE, 0U);
    (void)ticks();
}

static uint32_t greeting(uint32_t sequence) {
    const char *prefix = "GSafe G6 RS485 ";
    uint32_t digits[10], count = 0U, ok = 1U;
    do {
        digits[count++] = '0' + sequence % 10U;
        sequence /= 10U;
    } while (sequence != 0U);
    transmit_begin();
    for (uint32_t i = 0U; prefix[i] != '\0'; ++i) { ok &= send_byte((uint32_t)prefix[i]); }
    while (count != 0U) { ok &= send_byte(digits[--count]); }
    ok &= send_byte('\r');
    ok &= send_byte('\n');
    transmit_end();
    return ok;
}

static void echo_frame(const uint32_t *data, uint32_t count, uint32_t errors) {
    uint32_t ok = 1U;
    transmit_begin();
    for (uint32_t i = 0U; i < count; ++i) { ok &= send_byte(data[i]); }
    transmit_end();
    printf("%s RS485 RX %lu chars, framing/overflow=%lu: ",
           ok != 0U && errors == 0U ? "[PASS]" : "[FAIL]",
           (unsigned long)count, (unsigned long)errors);
    for (uint32_t i = 0U; i < count; ++i) { printf("%c", (int)data[i]); }
    printf("\n");
    (void)ticks();
}

int main(void) {
    board_init("08_rs485");
    board_output(PIN_485_DI, 1U);
    board_output(PIN_485_DE, 0U);
    board_input(PIN_485_RO);
    printf("RS485 9600 8N1; USB-RS485 with common GND. No local loopback with DE=1.\n");
    printf("Send at most 64 chars, then pause for the echo (5 ms idle gap).\n");
    last_tick = SysTick->VAL;
    uint32_t last_send = 0U, sequence = 0U, data[64], count = 0U, errors = 0U;
    uint32_t last_rx = 0U, active = 0U;
    for (;;) {
        uint32_t now = ticks();
        if (board_read(PIN_485_RO) == 0U) {
            uint32_t byte = 0U;
            active = 1U;
            if (receive_byte(&byte) != 0U) {
                if (count < 64U) { data[count++] = byte; }
                else { ++errors; }
            } else { ++errors; }
            last_rx = ticks();
            if (count == 0U && errors >= 1000U) {
                board_check(0U, "RS485 RO stays LOW; check +3V3_ISO, U24, U26 and A/B wiring");
                errors = 0U;
                (void)ticks();
            }
        } else if (active != 0U && now - last_rx >= (SystemCoreClock / 1000U) * 5U) {
            echo_frame(data, count, errors);
            count = 0U;
            errors = 0U;
            active = 0U;
        } else if (active == 0U && now - last_send >= SystemCoreClock * 2U) {
            last_send = now;
            if (greeting(++sequence) == 0U) {
                ++errors;
                active = 1U;
                last_rx = ticks();
            }
        }
    }
}
