/**
 * @file board.h
 * @brief GSafe G6 Rev1.2 pin map and helpers shared by the examples.
 *
 * GSAFE_XIP is 1 in the XIP build. PD0..PD5 are then the QSPI bus that the code runs from:
 * an XIP example must never configure or drive them (RS-485 and charger signals).
 * SRAM only accepts aligned 32-bit accesses: keep application data in uint32_t.
 */
#ifndef GSAFE_BOARD_H
#define GSAFE_BOARD_H

#include <stdint.h>
#include <stdio.h>
#include "mcu_device.h"
#include "gpio/neon_gpio.h"

typedef struct {
    GPIO_TypeDef *port;
    uint32_t pin; /* 0..7 */
} board_pin_t;

/* LEDs: anode to +3V3 through 1k, cathode on the MCU pin, so LOW = on. */
#define PIN_LED_BAT_OFF ((board_pin_t){GPIOB, 0U})  /* D7 red */
#define PIN_LED_BAT_ON ((board_pin_t){GPIOB, 1U})   /* D7 green */
#define PIN_LED_USE_BAT ((board_pin_t){GPIOB, 2U})  /* D8 red */
#define PIN_LED_USE_PWR ((board_pin_t){GPIOB, 3U})  /* D8 green */
#define PIN_LED_ALM_WAIT ((board_pin_t){GPIOB, 4U}) /* D9 red */
#define PIN_LED_ALM_WARN ((board_pin_t){GPIOB, 5U}) /* D9 green */
#define PIN_LED_LTE ((board_pin_t){GPIOE, 4U})      /* D13 red */

#define PIN_BUZZER ((board_pin_t){GPIOA, 7U})     /* Q3 -> SPK1, HIGH = on */
#define PIN_RELAY ((board_pin_t){GPIOA, 4U})      /* Q12 -> RL1 and D14, HIGH = on */
#define PIN_VIN_OK ((board_pin_t){GPIOB, 6U})     /* HIGH = +24V present, LOW below about 9 V */
#define PIN_IN_SEL_A ((board_pin_t){GPIOA, 0U})   /* inverted by P1: HIGH -> S0 = 0 */
#define PIN_IN_SEL_B ((board_pin_t){GPIOA, 1U})   /* inverted by P2: HIGH -> S1 = 0 */
#define PIN_LTE_RST ((board_pin_t){GPIOB, 7U})    /* HIGH pulls the modem pin LOW */
#define PIN_LTE_PWRKEY ((board_pin_t){GPIOE, 1U}) /* HIGH pulls PWRKEY_N LOW */
#define PIN_LTE_PTRG ((board_pin_t){GPIOE, 2U})   /* HIGH pulls PWRKEY (pin 34) LOW */
#define PIN_ETH_RST ((board_pin_t){GPIOD, 6U})    /* W5500 RSTn, LOW = reset */
#define PIN_ETH_INT ((board_pin_t){GPIOD, 7U})    /* W5500 INTn, LOW = interrupt */
#if !GSAFE_XIP
#define PIN_485_DI ((board_pin_t){GPIOD, 0U})
#define PIN_485_RO ((board_pin_t){GPIOD, 1U})
#define PIN_485_DE ((board_pin_t){GPIOD, 2U})   /* HIGH = transmit */
#define PIN_CHG_STAT ((board_pin_t){GPIOD, 3U}) /* LOW = charging */
#define PIN_CHG_PG ((board_pin_t){GPIOD, 4U})   /* LOW = +5V input good */
#define PIN_CHG_CE ((board_pin_t){GPIOD, 5U})   /* HIGH = charging disabled */
#endif

/** Start the timebase, turn LEDs, buzzer and modem controls off, and print the banner on UART0. */
void board_init(const char *name);

/** Configure one pin. Outputs start at @p level; inputs have no internal pull. */
void board_output(board_pin_t pin, uint32_t level);
void board_input(board_pin_t pin);
void board_write(board_pin_t pin, uint32_t level);
uint32_t board_read(board_pin_t pin);

/** GPIOF has no mux and the SDK driver rejects it, so read PF2/PF3 directly. Returns 0 or 1. */
uint32_t board_read_pf(uint32_t pin);

void board_led(board_pin_t led, uint32_t on);
void board_delay_us(uint32_t us);
void board_delay_ms(uint32_t ms);

/** Return the next UART0 key, or 0 when none is waiting. */
uint32_t board_key(void);

/** Print "[PASS] what" or "[FAIL] what" and return ok. */
uint32_t board_check(uint32_t ok, const char *what);

#endif
