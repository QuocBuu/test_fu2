/**
 * @file hal_board.c
 * @brief hal.h on the GSafe G6 board, from the code of examples 04 to 12.
 */
#include "hal.h"
#include "board.h"
#include "adc/neon_adc.h"
#include "crm/neon_crm.h"
#include "i2c/neon_i2c.h"
#include "rtc/neon_rtc.h"
#include "spi/neon_spi.h"
#include "trng/neon_trng.h"
#include "uart/neon_uart.h"

#ifndef APP_NAME /* 14_cmd_test shares this file */
#define APP_NAME "13_test_app"
#endif
#define TICK_MASK 0x00FFFFFFU
#define POLLS 100000U
#define LTE_RING 512U /* power of 2 */
#define SPI_CHUNK 32U /* 0.1 ms at 2.5 MHz */
#define PIN_ETH_CS ((board_pin_t){GPIOC, 7U})

static neon_uart_handle_t uarts[2];
static neon_i2c_handle_t i2c;
static neon_i2c_config_t i2c_config;
static neon_spi_config_t spi_config;
static uint32_t lte_ring[LTE_RING], lte_head, lte_tail;
static uint32_t last_tick, tick_rest, now_ms;

static board_pin_t led_pin(uint32_t index) {
    switch (index) {
        case LED_BAT_OFF: return PIN_LED_BAT_OFF;
        case LED_BAT_ON: return PIN_LED_BAT_ON;
        case LED_USE_BAT: return PIN_LED_USE_BAT;
        case LED_USE_PWR: return PIN_LED_USE_PWR;
        case LED_ALM_WAIT: return PIN_LED_ALM_WAIT;
        case LED_ALM_WARN: return PIN_LED_ALM_WARN;
        default: return PIN_LED_LTE;
    }
}

static void uart_start(uint32_t port, neon_uart_t instance, uint32_t baud) {
    neon_uart_config_t config;
    neon_uart_get_default_config(&config);
    config.baud_rate = baud;
    config.fifo_state = NEON_UART_FIFO_ENABLE;
    board_check(neon_uart_init(&uarts[port], instance) == NEON_OK &&
                    neon_uart_set_config(&uarts[port], &config) == NEON_OK,
                port == PORT_LTE ? "UART1 (LTE)" : "UART2 (RS-232)");
}

void hal_init(void) {
    board_init(APP_NAME);
    last_tick = SysTick->VAL;
    board_output(PIN_RELAY, 0U);
    board_output(PIN_IN_SEL_A, 1U);
    board_output(PIN_IN_SEL_B, 1U);
    board_input(PIN_VIN_OK);
    board_output(PIN_ETH_RST, 0U);
    board_input(PIN_ETH_INT);
    board_output(PIN_ETH_CS, 1U);
#if !GSAFE_XIP
    board_output(PIN_485_DI, 1U);
    board_output(PIN_485_DE, 0U);
    board_input(PIN_485_RO);
    board_output(PIN_CHG_CE, 0U);
    board_input(PIN_CHG_STAT);
    board_input(PIN_CHG_PG);
#endif
    uart_start(PORT_232, NEON_UART2, 9600U);
    uart_start(PORT_LTE, NEON_UART1, 115200U);

    neon_i2c_get_default_config(&i2c_config);
    board_check(neon_i2c_init(&i2c, NEON_I2C0) == NEON_OK && neon_i2c_set_config(&i2c, &i2c_config) == NEON_OK, "I2C0");
    board_check(neon_crm_peripheral_clock_enable(NEON_CRM_PERIPHERAL_ADC) == NEON_OK &&
                    neon_crm_peripheral_reset(NEON_CRM_PERIPHERAL_ADC) == NEON_OK, "ADC");

    /* 8-bit frames with PC7 as a GPIO chip select, so one W5500 frame can have any length. */
    neon_spi_get_default_config(&spi_config);
    spi_config.data_width = NEON_SPI_DATA_WIDTH_8BIT;
    spi_config.slave_select = NEON_SPI_SLAVE_SELECT_NONE;
    spi_config.clock_divider = (SystemCoreClock + 4999999U) / 5000000U - 1U; /* 2.5 MHz at most */
    spi_config.timing.between_frames = 1U;
    board_check(neon_spi_init(SPI0, &spi_config) == NEON_OK, "SPI0");
}

uint32_t hal_is_xip(void) { return GSAFE_XIP; }

/* The chip has no known serial number, so take the random number generator. When it does not answer, the ADC
 * noise is a weak replacement: two starts can then get the same number. */
uint32_t hal_boot_id(void) {
    uint32_t id = 2166136261U, value = 0U, before = 0U, changes = 0U;
    uint32_t ready = neon_crm_peripheral_clock_enable(NEON_CRM_PERIPHERAL_TRNG) == NEON_OK &&
                     neon_crm_peripheral_reset(NEON_CRM_PERIPHERAL_TRNG) == NEON_OK && neon_trng_init(RNG) == NEON_OK;
    for (uint32_t i = 0U; i < 4U && ready != 0U; ++i) {
        ready = neon_trng_get_random_number(RNG, &value, POLLS) == NEON_OK;
        changes += value != before;
        before = value;
        id = (id ^ value) * 16777619U;
    }
    (void)neon_trng_deinit(RNG);
    for (uint32_t i = 0U; i < 16U; ++i) {
        (void)hal_adc(i & 1U, &value);
        id = (id ^ value) * 16777619U;
    }
    (void)board_check(ready != 0U && changes >= 2U, "Random number generator (boot number)");
    return id;
}

/* Move received LTE bytes out of the small UART FIFO: 115200 baud is 11 bytes per ms. */
static void lte_drain(void) {
    uint32_t byte = 0U;
    for (uint32_t i = 0U; i < 32U; ++i) {
        neon_status_t status = neon_uart_try_receive(&uarts[PORT_LTE], &byte);
        if (status == NEON_TIMEOUT) { return; }
        if (status != NEON_OK) {
            neon_uart_clear_error(&uarts[PORT_LTE]);
        } else if (lte_head - lte_tail < LTE_RING) {
            lte_ring[lte_head++ % LTE_RING] = byte & 0xFFU;
        }
    }
}

/* Every wait of the app calls this, so it also empties the LTE UART. */
uint32_t hal_ms(void) {
    lte_drain();
    uint32_t now = SysTick->VAL;
    uint32_t per_ms = SystemCoreClock / 1000U;
    tick_rest += (last_tick - now) & TICK_MASK;
    last_tick = now;
    now_ms += tick_rest / per_ms;
    tick_rest %= per_ms;
    return now_ms;
}

void hal_wait_ms(uint32_t ms) {
    uint32_t start = hal_ms();
    while (hal_ms() - start < ms) {}
}

void hal_led(uint32_t index, uint32_t on) { board_led(led_pin(index), on); }
void hal_buzzer(uint32_t on) { board_write(PIN_BUZZER, on); }
void hal_relay(uint32_t on) { board_write(PIN_RELAY, on); }
uint32_t hal_input_read(void) { return (board_read_pf(2U) << 1) | board_read_pf(3U); }
uint32_t hal_vin_ok(void) { return board_read(PIN_VIN_OK); }
void hal_lte_pwrkey(uint32_t on) { board_write(PIN_LTE_PWRKEY, on); }
void hal_eth_reset(uint32_t active) { board_write(PIN_ETH_RST, active == 0U); }

void hal_input_select(uint32_t channel) {
    board_write(PIN_IN_SEL_A, (channel & 1U) == 0U);
    board_write(PIN_IN_SEL_B, (channel & 2U) == 0U);
}

uint32_t hal_adc(uint32_t channel, uint32_t *raw) {
    neon_adc_config_t config;
    uint32_t samples[8] = {0U}, sum = 0U;
    neon_adc_get_default_config(&config);
    config.channel = channel;
    config.sample_count = 16U;
    neon_status_t status = neon_adc_init(ADC, &config);
    if (status == NEON_OK) { status = neon_adc_start_conversion(ADC); }
    if (status == NEON_OK) { status = neon_adc_read_samples(ADC, (uint16_t *)samples, 16U, POLLS); }
    (void)neon_adc_deinit(ADC);
    if (status != NEON_OK) { return 0U; }
    for (uint32_t i = 0U; i < 16U; ++i) { sum += (samples[i / 2U] >> (16U * (i % 2U))) & 0xFFFFU; }
    *raw = sum / 16U;
    return *raw <= 4095U;
}

uint32_t hal_eeprom_read(uint32_t address, uint32_t *data, uint32_t count) {
    uint32_t pointer = (address >> 8) | ((address & 0xFFU) << 8), packed[16] = {0U};
    if (neon_i2c_master_transmit(&i2c, 0x50U, (const uint8_t *)&pointer, 2U, POLLS) != NEON_OK ||
        neon_i2c_master_receive(&i2c, 0x50U, (uint8_t *)packed, (uint16_t)count, POLLS) != NEON_OK) {
        (void)neon_i2c_set_config(&i2c, &i2c_config);
        return 0U;
    }
    for (uint32_t i = 0U; i < count; ++i) { data[i] = (packed[i / 4U] >> (8U * (i % 4U))) & 0xFFU; }
    return 1U;
}

uint32_t hal_eeprom_write(uint32_t address, const uint32_t *data, uint32_t count) {
    uint32_t packed[17] = {0U};
    packed[0] = (address >> 8) | ((address & 0xFFU) << 8);
    for (uint32_t i = 0U; i < count; ++i) {
        packed[(i + 2U) / 4U] |= (data[i] & 0xFFU) << (8U * ((i + 2U) % 4U));
    }
    uint32_t ok = neon_i2c_master_transmit(&i2c, 0x50U, (const uint8_t *)packed, (uint16_t)(count + 2U), POLLS) == NEON_OK;
    hal_wait_ms(6U);
    if (ok == 0U) { (void)neon_i2c_set_config(&i2c, &i2c_config); }
    return ok;
}

uint32_t hal_rtc_start(void) {
    const neon_rtc_config_t config = {.clock_frequency_hz = 0U, .prescaler = 327U};
    const neon_rtc_date_t date = {.year = 2026U, .month = 1U, .date = 1U, .day = 0U};
    const neon_rtc_time_t time = {.hour = 0U, .minute = 0U, .second = 0U};
    return neon_crm_peripheral_clock_enable(NEON_CRM_PERIPHERAL_RTC) == NEON_OK &&
           neon_crm_peripheral_reset(NEON_CRM_PERIPHERAL_RTC) == NEON_OK && neon_rtc_init(RTC, &config) == NEON_OK &&
           neon_rtc_set_date(RTC, &date) == NEON_OK && neon_rtc_set_time(RTC, &time) == NEON_OK;
}

uint32_t hal_rtc_seconds(uint32_t *seconds) {
    neon_rtc_time_t time = {0U};
    if (neon_rtc_get_time(RTC, &time) != NEON_OK) { return 0U; }
    *seconds = time.hour * 3600U + time.minute * 60U + time.second;
    return 1U;
}

uint32_t hal_uart_tx(uint32_t port, uint32_t byte) {
    return neon_uart_transmit(&uarts[port], (const uint8_t *)&byte, 1U, POLLS) == NEON_OK;
}

uint32_t hal_uart_rx(uint32_t port, uint32_t *byte) {
    if (port == PORT_LTE) {
        lte_drain();
        if (lte_head == lte_tail) { return 0U; }
        *byte = lte_ring[lte_tail++ % LTE_RING];
        return 1U;
    }
    neon_status_t status = neon_uart_try_receive(&uarts[port], byte);
    if (status == NEON_OK) {
        *byte &= 0xFFU;
        return 1U;
    }
    if (status != NEON_TIMEOUT) { neon_uart_clear_error(&uarts[port]); }
    return 0U;
}

void hal_w5500(uint32_t address, uint32_t control, uint32_t *data, uint32_t count) {
    uint32_t head[3] = {address >> 8, address & 0xFFU, control}, ignored[3];
    board_write(PIN_ETH_CS, 0U);
    neon_status_t status = neon_spi_transmit_receive_words(SPI0, head, ignored, 3U, POLLS);
    for (uint32_t i = 0U; i < count && status == NEON_OK; i += SPI_CHUNK) {
        uint32_t n = count - i < SPI_CHUNK ? count - i : SPI_CHUNK;
        status = neon_spi_transmit_receive_words(SPI0, &data[i], &data[i], (uint16_t)n, POLLS);
        lte_drain();
    }
    board_write(PIN_ETH_CS, 1U);
    if (status != NEON_OK) { (void)neon_spi_init(SPI0, &spi_config); }
    for (uint32_t i = 0U; i < count; ++i) { data[i] = status == NEON_OK ? data[i] & 0xFFU : 0U; }
}

#if GSAFE_XIP
/* PD0..PD5 carry the code in the XIP build. */
void hal_charge(uint32_t enable) { (void)enable; }
uint32_t hal_chg_stat(void) { return 1U; }
uint32_t hal_chg_pg(void) { return 1U; }
void hal_485_send(const uint32_t *data, uint32_t count) { (void)data; (void)count; }
uint32_t hal_485_listen(uint32_t *data, uint32_t count, uint32_t ms) { (void)data; (void)count; (void)ms; return 0U; }
#else
void hal_charge(uint32_t enable) { board_write(PIN_CHG_CE, enable == 0U); }
uint32_t hal_chg_stat(void) { return board_read(PIN_CHG_STAT); }
uint32_t hal_chg_pg(void) { return board_read(PIN_CHG_PG); }

/* Wait until half_bits half-bits at 9600 baud after start. */
static void bit_wait(uint32_t start, uint32_t half_bits) {
    uint32_t deadline = (SystemCoreClock * half_bits + 9600U) / 19200U;
    while (((start - SysTick->VAL) & TICK_MASK) < deadline) {}
}

void hal_485_send(const uint32_t *data, uint32_t count) {
    board_write(PIN_485_DE, 1U);
    hal_wait_ms(2U); /* P5 is a slow optocoupler */
    for (uint32_t i = 0U; i < count; ++i) {
        uint32_t start = SysTick->VAL;
        board_write(PIN_485_DI, 0U);
        for (uint32_t bit = 0U; bit < 8U; ++bit) {
            bit_wait(start, 2U * (bit + 1U));
            board_write(PIN_485_DI, (data[i] >> bit) & 1U);
        }
        bit_wait(start, 18U);
        board_write(PIN_485_DI, 1U);
        bit_wait(start, 20U);
        (void)hal_ms();
    }
    hal_wait_ms(1U);
    board_write(PIN_485_DE, 0U);
}

uint32_t hal_485_listen(uint32_t *data, uint32_t count, uint32_t ms) {
    uint32_t received = 0U, begin = hal_ms();
    while (received < count && hal_ms() - begin < ms) {
        if (board_read(PIN_485_RO) != 0U) { continue; }
        uint32_t start = SysTick->VAL, value = 0U;
        bit_wait(start, 1U);
        if (board_read(PIN_485_RO) != 0U) { continue; }
        for (uint32_t bit = 0U; bit < 8U; ++bit) {
            bit_wait(start, 3U + 2U * bit);
            value |= board_read(PIN_485_RO) << bit;
        }
        bit_wait(start, 19U);
        if (board_read(PIN_485_RO) != 0U) { data[received++] = value; }
    }
    return received;
}
#endif
