/**
 * @file main.c
 * @brief W5500 register checks and autonomous ICMP ping.
 */
#include "board.h"
#include "spi/neon_spi.h"

#define TIMEOUT_POLLS 1000000U

static uint32_t access_byte(uint32_t address, uint32_t write, uint32_t data, uint32_t *result) {
    uint32_t tx = (address << 16) | (write != 0U ? 0x0400U : 0U) | (data & 0xFFU), rx = 0U;
    if (neon_spi_transmit_receive_words(SPI0, &tx, &rx, 1U, TIMEOUT_POLLS) != NEON_OK) { return 0U; }
    *result = rx & 0xFFU;
    return 1U;
}

static uint32_t write_check(uint32_t address, uint32_t value) {
    uint32_t actual = 0U;
    return access_byte(address, 1U, value, &actual) &&
           access_byte(address, 0U, 0U, &actual) && actual == value;
}

static uint32_t register_test(void) {
    uint32_t saved = 0U;
    if (access_byte(0x001BU, 0U, 0U, &saved) == 0U) { return 0U; }
    uint32_t ok = write_check(0x001BU, 0x55U) && write_check(0x001BU, 0xAAU);
    uint32_t restored = write_check(0x001BU, saved);
    return ok && restored;
}

static uint32_t configure_bytes(uint32_t address, const uint32_t *data, uint32_t count,
                                const char *name, uint32_t hex) {
    uint32_t ok = 1U, actual[6] = {0U};
    for (uint32_t i = 0U; i < count; ++i) {
        uint32_t ignored = 0U;
        if (access_byte(address + i, 1U, data[i], &ignored) == 0U) { ok = 0U; }
    }
    for (uint32_t i = 0U; i < count; ++i) {
        if (access_byte(address + i, 0U, 0U, &actual[i]) == 0U || actual[i] != data[i]) { ok = 0U; }
    }
    printf("%s %s readback=", ok != 0U ? "[PASS]" : "[FAIL]", name);
    for (uint32_t i = 0U; i < count; ++i) {
        if (hex != 0U) { printf("%02lX", (unsigned long)actual[i]); }
        else { printf("%lu", (unsigned long)actual[i]); }
        if (i + 1U < count) { printf("%c", hex != 0U ? ':' : '.'); }
    }
    printf("\n");
    return ok;
}

int main(void) {
    board_init("09_ethernet");
    board_output(PIN_ETH_RST, 0U);
    board_input(PIN_ETH_INT);
    board_delay_ms(2U);
    board_write(PIN_ETH_RST, 1U);
    board_delay_ms(200U);
    neon_spi_config_t config;
    neon_spi_get_default_config(&config);
    config.clock_polarity = NEON_SPI_POLARITY_LOW;
    config.clock_phase = NEON_SPI_PHASE_1EDGE;
    config.data_width = NEON_SPI_DATA_WIDTH_32BIT;
    config.slave_select = NEON_SPI_SLAVE_SELECT_0;
    uint32_t divisor = (SystemCoreClock + 1999999U) / 2000000U;
    config.clock_divider = divisor != 0U ? divisor - 1U : 0U;
    config.timing.slave_select_to_clock = (SystemCoreClock + 999999U) / 1000000U;
    config.timing.clock_to_slave_select = config.timing.slave_select_to_clock;
    if (!board_check(neon_spi_init(SPI0, &config) == NEON_OK, "SPI0 32-bit frames, hardware SS0")) { return 0; }
    uint32_t hz = 0U, version = 0U;
    if (!board_check(neon_spi_get_clock_frequency(SPI0, &hz) == NEON_OK && hz == 1000000U,
                     "SPI0 SCK 1 MHz")) { return 0; }
    uint32_t read_ok = access_byte(0x0039U, 0U, 0U, &version);
    printf("VERSIONR=0x%02lX\n", (unsigned long)version);
    if (!board_check(read_ok && version == 0x04U, "W5500 VERSIONR 0x0039 == 0x04")) { return 0; }
    if (!board_check(register_test(), "W5500 RCR write/read-back and restore")) { return 0; }
    const uint32_t mac[6] = {0x02U, 0x47U, 0x53U, 0x41U, 0x46U, 0x45U};
    const uint32_t ip[4] = {192U, 168U, 100U, 200U}, mask[4] = {255U, 255U, 255U, 0U};
    const uint32_t gateway[4] = {192U, 168U, 100U, 1U};
    uint32_t ok = configure_bytes(0x0009U, mac, 6U, "MAC", 1U);
    ok &= configure_bytes(0x000FU, ip, 4U, "IP", 0U);
    ok &= configure_bytes(0x0005U, mask, 4U, "mask", 0U);
    ok &= configure_bytes(0x0001U, gateway, 4U, "gateway", 0U);
    if (!board_check(ok, "W5500 network configuration")) { return 0; }
    printf("Connect LAN; from 192.168.100.x run: ping 192.168.100.200\n");
    printf("W5500 answers ping itself; no socket or IP stack is needed.\n");
    uint32_t previous = 2U;
    for (;;) {
        uint32_t phy = 0U;
        if (access_byte(0x002EU, 0U, 0U, &phy) == 0U) { board_check(0U, "W5500 PHY read"); }
        else if ((phy & 1U) != previous) {
            previous = phy & 1U;
            printf("[LINK] %s (PHYCFGR=0x%02lX)\n", previous != 0U ? "UP" : "DOWN", (unsigned long)phy);
        }
        board_delay_ms(100U);
    }
}
