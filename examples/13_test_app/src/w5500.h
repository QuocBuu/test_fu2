/**
 * @file w5500.h
 * @brief W5500 register access. Block 0 = common, w5500_reg(s) = socket, s*4+2 = TX, s*4+3 = RX buffer.
 */
#ifndef W5500_H
#define W5500_H
#include <stdint.h>

#define SN_CR 0x01U
#define SN_SR 0x03U
#define SN_PORT 0x04U
#define SN_DIPR 0x0CU
#define SN_DPORT 0x10U
#define SN_TX_FSR 0x20U
#define SN_TX_WR 0x24U
#define SN_RX_RSR 0x26U
#define SN_RX_RD 0x28U
#define CR_OPEN 0x01U
#define CR_LISTEN 0x02U
#define CR_CONNECT 0x04U
#define CR_DISCON 0x08U
#define CR_CLOSE 0x10U
#define CR_SEND 0x20U
#define CR_RECV 0x40U
#define SR_CLOSED 0x00U
#define SR_INIT 0x13U
#define SR_LISTEN 0x14U
#define SR_ESTABLISHED 0x17U
#define SR_CLOSE_WAIT 0x1CU
#define SR_UDP 0x22U

void w5500_frame(uint32_t block, uint32_t address, uint32_t write, uint32_t *data, uint32_t count);
uint32_t w5500_get8(uint32_t block, uint32_t address);
uint32_t w5500_get16(uint32_t block, uint32_t address);
void w5500_put16(uint32_t block, uint32_t address, uint32_t value);
void w5500_put_bytes(uint32_t block, uint32_t address, const uint32_t *data, uint32_t count);
void w5500_command(uint32_t s, uint32_t value);
uint32_t w5500_stable16(uint32_t s, uint32_t address);
uint32_t w5500_send_words(uint32_t s, uint32_t *data, uint32_t count);
uint32_t w5500_send_flash(uint32_t s, const unsigned char *data, uint32_t count);
void w5500_put8(uint32_t block, uint32_t address, uint32_t value);
uint32_t w5500_reg(uint32_t s);
#endif
