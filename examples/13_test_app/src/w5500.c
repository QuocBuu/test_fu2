/**
 * @file w5500.c
 * @brief W5500 register access and buffered socket transmit.
 */
#include "w5500.h"
#include "hal.h"

#define CHUNK 128U
#define SEND_MS 1000U

void w5500_frame(uint32_t block, uint32_t address, uint32_t write, uint32_t *data, uint32_t count) {
    hal_w5500(address & 0xFFFFU, (block << 3) | (write << 2), data, count);
}
uint32_t w5500_get8(uint32_t block, uint32_t address) {
    uint32_t value = 0U;
    w5500_frame(block, address, 0U, &value, 1U);
    return value;
}
void w5500_put8(uint32_t block, uint32_t address, uint32_t value) { w5500_frame(block, address, 1U, &value, 1U); }
uint32_t w5500_get16(uint32_t block, uint32_t address) {
    uint32_t v[2] = {0U};
    w5500_frame(block, address, 0U, v, 2U);
    return (v[0] << 8) | v[1];
}
void w5500_put16(uint32_t block, uint32_t address, uint32_t value) {
    uint32_t v[2] = {(value >> 8) & 0xFFU, value & 0xFFU};
    w5500_frame(block, address, 1U, v, 2U);
}
void w5500_put_bytes(uint32_t block, uint32_t address, const uint32_t *data, uint32_t count) {
    uint32_t copy[6];
    for (uint32_t i = 0U; i < count; ++i) { copy[i] = data[i]; }
    w5500_frame(block, address, 1U, copy, count);
}
uint32_t w5500_reg(uint32_t s) { return s * 4U + 1U; }

void w5500_command(uint32_t s, uint32_t value) {
    w5500_put8(w5500_reg(s), SN_CR, value);
    for (uint32_t start = hal_ms(); w5500_get8(w5500_reg(s), SN_CR) != 0U && hal_ms() - start < 10U;) {}
}

/* The size registers change while they are read: accept two equal reads. */
uint32_t w5500_stable16(uint32_t s, uint32_t address) {
    uint32_t value = w5500_get16(w5500_reg(s), address);
    for (uint32_t i = 0U; i < 5U; ++i) {
        uint32_t again = w5500_get16(w5500_reg(s), address);
        if (again == value) { return value; }
        value = again;
    }
    return 0U;
}

/* Send one chunk of at most CHUNK bytes; waits for buffer space while the peer keeps reading. */
static uint32_t send_chunk(uint32_t s, uint32_t *data, uint32_t count) {
    uint32_t start = hal_ms();
    while (w5500_stable16(s, SN_TX_FSR) < count) {
        uint32_t state = w5500_get8(w5500_reg(s), SN_SR);
        if ((state != SR_ESTABLISHED && state != SR_CLOSE_WAIT && state != SR_UDP) || hal_ms() - start > SEND_MS) { return 0U; }
    }
    uint32_t pointer = w5500_get16(w5500_reg(s), SN_TX_WR);
    w5500_frame(s * 4U + 2U, pointer, 1U, data, count);
    w5500_put16(w5500_reg(s), SN_TX_WR, pointer + count);
    w5500_command(s, CR_SEND);
    return 1U;
}

uint32_t w5500_send_words(uint32_t s, uint32_t *data, uint32_t count) {
    for (uint32_t i = 0U; i < count; i += CHUNK) {
        if (send_chunk(s, &data[i], count - i < CHUNK ? count - i : CHUNK) == 0U) { return 0U; }
    }
    return 1U;
}

uint32_t w5500_send_flash(uint32_t s, const unsigned char *data, uint32_t count) {
    uint32_t chunk[CHUNK];
    for (uint32_t i = 0U; i < count;) {
        uint32_t n = 0U;
        while (n < CHUNK && i < count) { chunk[n++] = data[i++]; }
        if (send_chunk(s, chunk, n) == 0U) { return 0U; }
    }
    return 1U;
}
