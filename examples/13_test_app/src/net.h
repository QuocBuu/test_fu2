/**
 * @file net.h
 * @brief W5500 driver, DHCP client and HTTP server of the test app.
 */
#ifndef NET_H
#define NET_H
#include <stdint.h>

typedef struct {
    uint32_t version, link, dhcp; /* dhcp: 0 searching, 1 leased, 2 static fallback */
    uint32_t ip[4];
} net_info_t;

void net_init(void);
void net_poll(void);
const net_info_t *net_info(void);
#endif
