/**
 * @file hal.h
 * @brief Hardware layer of the test app: hal_board.c on the board, ../sim/hal_sim.c on the PC.
 * Byte streams use one uint32_t per byte, because SRAM only accepts 32-bit accesses.
 */
#ifndef HAL_H
#define HAL_H
#include <stdint.h>

#define LED_COUNT 7U
enum { LED_BAT_OFF, LED_BAT_ON, LED_USE_BAT, LED_USE_PWR, LED_ALM_WAIT, LED_ALM_WARN, LED_LTE };
enum { PORT_232, PORT_LTE };

void hal_init(void);
uint32_t hal_is_xip(void);
uint32_t hal_boot_id(void); /* random number, call once at the start */
uint32_t hal_ms(void); /* call at least every 800 ms */
void hal_wait_ms(uint32_t ms);

void hal_led(uint32_t index, uint32_t on);
void hal_buzzer(uint32_t on);
void hal_relay(uint32_t on);
void hal_input_select(uint32_t channel); /* 0..3, then wait 5 ms */
uint32_t hal_input_read(void);           /* PF2 << 1 | PF3: 0 open, 2 EOL, 3 shorted, 1 fault */
uint32_t hal_vin_ok(void);
uint32_t hal_adc(uint32_t channel, uint32_t *raw); /* average of 16; returns 1 on success */
void hal_charge(uint32_t enable);
uint32_t hal_chg_stat(void); /* 0 = charging */
uint32_t hal_chg_pg(void);   /* 0 = +5V input good */
uint32_t hal_eeprom_read(uint32_t address, uint32_t *data, uint32_t count);        /* count <= 64 */
uint32_t hal_eeprom_write(uint32_t address, const uint32_t *data, uint32_t count); /* within a page */
uint32_t hal_rtc_start(void);
uint32_t hal_rtc_seconds(uint32_t *seconds); /* seconds of the day */
uint32_t hal_uart_tx(uint32_t port, uint32_t byte);
uint32_t hal_uart_rx(uint32_t port, uint32_t *byte); /* returns 1 when a byte was waiting */
void hal_485_send(const uint32_t *data, uint32_t count);
/** Listen until @p count bytes arrived or @p ms passed. Blocks; returns the byte count. */
uint32_t hal_485_listen(uint32_t *data, uint32_t count, uint32_t ms);
void hal_lte_pwrkey(uint32_t on);
void hal_eth_reset(uint32_t active);
/** One W5500 SPI frame: 16-bit address, control byte, then @p count data bytes. */
void hal_w5500(uint32_t address, uint32_t control, uint32_t *data, uint32_t count);
#endif
