/**
 * @file main.c
 * @brief Save, test and restore the last M24256 page.
 */
#include "board.h"
#include "i2c/neon_i2c.h"

#define PAGE_ADDRESS 0x7FC0U
#define PAGE_BYTES 64U
#define TIMEOUT_POLLS 1000000U

static neon_i2c_handle_t i2c;
static neon_i2c_config_t config;

static uint32_t read_page(uint32_t *data) {
    uint32_t pointer = (PAGE_ADDRESS >> 8) | ((PAGE_ADDRESS & 0xFFU) << 8);
    uint32_t packed[PAGE_BYTES / 4U] = {0U};
    if (neon_i2c_master_transmit(&i2c, 0x50U, (const uint8_t *)&pointer, 2U, TIMEOUT_POLLS) != NEON_OK ||
        neon_i2c_master_receive(&i2c, 0x50U, (uint8_t *)packed, PAGE_BYTES, TIMEOUT_POLLS) != NEON_OK) {
        return 0U;
    }
    for (uint32_t i = 0U; i < PAGE_BYTES; ++i) {
        data[i] = (packed[i / 4U] >> (8U * (i % 4U))) & 0xFFU;
    }
    return 1U;
}

static uint32_t write_page(const uint32_t *data) {
    uint32_t packed[(PAGE_BYTES + 2U + 3U) / 4U] = {0U};
    packed[0] = (PAGE_ADDRESS >> 8) | ((PAGE_ADDRESS & 0xFFU) << 8);
    for (uint32_t i = 0U; i < PAGE_BYTES; ++i) {
        uint32_t position = i + 2U;
        packed[position / 4U] |= (data[i] & 0xFFU) << (8U * (position % 4U));
    }
    neon_status_t status = neon_i2c_master_transmit(&i2c, 0x50U, (const uint8_t *)packed,
                                                  PAGE_BYTES + 2U, TIMEOUT_POLLS);
    /* Even a partial transfer can start a write cycle after STOP. */
    board_delay_ms(6U);
    return status == NEON_OK;
}

static uint32_t verify_page(const uint32_t *expected) {
    uint32_t actual[PAGE_BYTES];
    if (read_page(actual) == 0U) { return 0U; }
    for (uint32_t i = 0U; i < PAGE_BYTES; ++i) {
        if (actual[i] != expected[i]) { return 0U; }
    }
    return 1U;
}

static uint32_t test_page(void) {
    uint32_t saved[PAGE_BYTES], pattern[PAGE_BYTES];
    if (!board_check(read_page(saved), "EEPROM save 0x7FC0..0x7FFF")) { return 0U; }
    for (uint32_t i = 0U; i < PAGE_BYTES; ++i) { pattern[i] = (i * 37U + 0x5AU) & 0xFFU; }
    uint32_t ok = write_page(pattern) && verify_page(pattern);
    board_check(ok, "EEPROM pattern");
    if (ok != 0U) {
        for (uint32_t i = 0U; i < PAGE_BYTES; ++i) { pattern[i] ^= 0xFFU; }
        ok = write_page(pattern) && verify_page(pattern);
        board_check(ok, "EEPROM inverse");
    }
    /* Recover a faulted driver before restoring the saved page. */
    if (ok == 0U) { (void)neon_i2c_set_config(&i2c, &config); }
    uint32_t restored = write_page(saved);
    uint32_t verified = verify_page(saved);
    board_check(restored && verified, "EEPROM original page restored and verified");
    board_check(ok && restored && verified, "EEPROM complete test");
    return restored && verified;
}

int main(void) {
    board_init("05_eeprom");
    neon_i2c_get_default_config(&config);
    if (!board_check(neon_i2c_init(&i2c, NEON_I2C0) == NEON_OK &&
                     neon_i2c_set_config(&i2c, &config) == NEON_OK, "I2C0 PA5/PA6, 0x50")) { return 0; }
    for (uint32_t attempt = 1U; attempt <= 3U; ++attempt) {
        printf("[EEPROM] test %lu/3, last 64-byte page only\n", (unsigned long)attempt);
        if (test_page() == 0U) { break; }
        if (attempt < 3U) { board_delay_ms(10000U); }
    }
    printf("[EEPROM] stopped to limit wear; reset to run again.\n");
    for (;;) { board_delay_ms(1000U); }
}
