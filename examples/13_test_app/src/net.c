/**
 * @file net.c
 * @brief W5500 driver, DHCP client and HTTP server of the test app.
 */
#include "net.h"
#include <stddef.h>
#include <stdio.h>
#include "app.h"
#include "hal.h"
#include "mqtt.h"
#include "text.h"
#include "w5500.h"
#include "web_page.h"

/* Used when no DHCP server answers: 192.168.100.200/24. */
#define STATIC_IP {192U, 168U, 100U, 200U}
#define STATIC_GATEWAY {192U, 168U, 100U, 1U}
#define STATIC_MASK {255U, 255U, 255U, 0U}
#define DHCP_WAIT_MS 10000U
#define DHCP_RETRY_MS 3000U

#define HTTP_SOCKETS 6U /* browsers open several connections at once */
#define DHCP_SOCKET 7U
#define REQUEST_MAX 1024U
#define RESPONSE_MAX 10240U /* /api/state with three full binary receive buffers */
#define IDLE_MS 2000U

static const uint32_t mac[6] = {0x02U, 0x47U, 0x53U, 0x41U, 0x46U, 0x45U};
static net_info_t info;
static uint32_t request[REQUEST_MAX], response[RESPONSE_MAX];
static uint32_t since[HTTP_SOCKETS], last_state[HTTP_SOCKETS];
static uint32_t link_at, link_checked, dhcp_sent, dhcp_xid, lease_at, lease_s, offered[4], server[4], packet[600];
static uint32_t dhcp_requesting;

/* ---- HTTP ---- */
static void send_head(uint32_t s, const char *status, const char *type, uint32_t length) {
    uint32_t head[256];
    text_t text = {head, 0U, 256U};
    text_str(&text, "HTTP/1.1 ");
    text_str(&text, status);
    text_str(&text, "\r\nContent-Type: ");
    text_str(&text, type);
    text_str(&text, "\r\nContent-Length: ");
    text_num(&text, length);
    text_str(&text, "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
    (void)w5500_send_words(s, head, text.count);
}

static void send_error(uint32_t s, const char *status) {
    send_head(s, status, "text/plain", 0U);
}

/* Content-Length value, 0 when absent, REQUEST_MAX when too large or malformed. */
static uint32_t content_length(uint32_t head_end) {
    for (uint32_t i = 0U; i + 16U < head_end; ++i) {
        const char *name = "\ncontent-length:";
        uint32_t j = 0U;
        while (name[j] != '\0') {
            uint32_t c = request[i + j];
            if (c >= 'A' && c <= 'Z') { c += 32U; }
            if (c != (uint32_t)name[j]) { break; }
            ++j;
        }
        if (name[j] != '\0') { continue; }
        uint32_t value = 0U, digits = 0U;
        for (i += j; request[i] == ' '; ++i) {}
        for (; request[i] >= '0' && request[i] <= '9'; ++i, ++digits) {
            value = value * 10U + request[i] - '0';
            if (value >= REQUEST_MAX) { return REQUEST_MAX; }
        }
        return digits != 0U ? value : REQUEST_MAX;
    }
    return 0U;
}

static uint32_t starts(const char *s) {
    uint32_t i = 0U;
    while (s[i] != '\0' && request[i] == (uint32_t)s[i]) { ++i; }
    return s[i] == '\0';
}

/* Returns 1 when the request was answered, 0 when more data is needed. */
static uint32_t serve(uint32_t s, uint32_t count) {
    uint32_t head_end = text_find(request, count, 0U, "\r\n\r\n");
    if (head_end == 0U) {
        if (count < REQUEST_MAX) { return 0U; }
        send_error(s, "431 Request Header Fields Too Large");
        return 1U;
    }
    uint32_t length = content_length(head_end);
    if (head_end + length > REQUEST_MAX) {
        send_error(s, "413 Content Too Large");
        return 1U;
    }
    if (count < head_end + length) { return 0U; }
    text_t text = {response, 0U, RESPONSE_MAX};
    if (starts("GET / ") || starts("GET /?")) {
        send_head(s, "200 OK", "text/html; charset=utf-8\r\nContent-Encoding: gzip", sizeof(web_page));
        (void)w5500_send_flash(s, web_page, sizeof(web_page));
    } else if (starts("GET /api/state ")) {
        app_state_json(&text);
        send_head(s, "200 OK", "application/json", text.count);
        (void)w5500_send_words(s, response, text.count);
    } else if (starts("POST /api/cmd ")) {
        uint32_t ok = app_command(&request[head_end], length);
        text_str(&text, ok == 1U ? "{\"ok\":1}" : ok == 0U ? "{\"ok\":0}" : "{\"ok\":0,\"busy\":1}");
        send_head(s, ok == 1U ? "200 OK" : "400 Bad Request", "application/json", text.count);
        (void)w5500_send_words(s, response, text.count);
    } else {
        send_error(s, "404 Not Found");
    }
    return 1U;
}

static void http_poll(uint32_t s) {
    uint32_t state = w5500_get8(w5500_reg(s), SN_SR);
    if (state != last_state[s]) {
        last_state[s] = state;
        since[s] = hal_ms();
    }
    switch (state) {
        case SR_CLOSED:
            w5500_put8(w5500_reg(s), 0U, 0x01U); /* TCP */
            w5500_put16(w5500_reg(s), SN_PORT, 80U);
            w5500_command(s, CR_OPEN);
            break;
        case SR_INIT: w5500_command(s, CR_LISTEN); break;
        case SR_LISTEN: break;
        case SR_ESTABLISHED:
        case SR_CLOSE_WAIT: {
            /* Leave the data in the W5500 until the request is complete, so sockets share one buffer. */
            uint32_t count = w5500_stable16(s, SN_RX_RSR);
            if (count > REQUEST_MAX) { count = REQUEST_MAX; }
            if (count != 0U) {
                uint32_t pointer = w5500_get16(w5500_reg(s), SN_RX_RD);
                w5500_frame(s * 4U + 3U, pointer, 0U, request, count);
                if (serve(s, count) != 0U) {
                    w5500_put16(w5500_reg(s), SN_RX_RD, pointer + w5500_stable16(s, SN_RX_RSR));
                    w5500_command(s, CR_RECV);
                    w5500_command(s, CR_DISCON);
                    break;
                }
            }
            if (state == SR_CLOSE_WAIT || hal_ms() - since[s] > IDLE_MS) { w5500_command(s, CR_DISCON); }
            break;
        }
        default: /* closing: do not let a silent peer hold the socket */
            if (hal_ms() - since[s] > IDLE_MS) { w5500_command(s, CR_CLOSE); }
            break;
    }
}

/* ---- DHCP ---- */
static void apply_ip(const uint32_t *ip, const uint32_t *mask, const uint32_t *gateway, uint32_t source) {
    uint32_t changed = info.dhcp != source;
    for (uint32_t i = 0U; i < 4U; ++i) {
        changed |= info.ip[i] != ip[i];
        info.ip[i] = ip[i];
    }
    w5500_put_bytes(0U, 0x0001U, gateway, 4U);
    w5500_put_bytes(0U, 0x0005U, mask, 4U);
    w5500_put_bytes(0U, 0x000FU, ip, 4U);
    info.dhcp = source;
    if (changed != 0U) {
        printf("\n>>> WEB: http://%lu.%lu.%lu.%lu/  (%s)\n\n", (unsigned long)ip[0], (unsigned long)ip[1],
               (unsigned long)ip[2], (unsigned long)ip[3], source == 1U ? "DHCP" : "static, no DHCP answer");
    }
}

/* The lease is over or refused: this address may belong to somebody else now. */
static void drop_ip(void) {
    const uint32_t none[4] = {0U};
    printf("[DHCP] address given up\n");
    for (uint32_t i = 0U; i < 4U; ++i) { info.ip[i] = 0U; }
    w5500_put_bytes(0U, 0x000FU, none, 4U);
    info.dhcp = 0U;
    dhcp_requesting = 0U;
    link_at = hal_ms();
    dhcp_sent = link_at - DHCP_RETRY_MS;
}

static void dhcp_send(uint32_t type) {
    text_t text = {packet, 0U, 600U};
    const uint32_t broadcast[4] = {255U, 255U, 255U, 255U};
    text_char(&text, 1U); text_char(&text, 1U); text_char(&text, 6U); text_char(&text, 0U);
    for (uint32_t i = 0U; i < 4U; ++i) { text_char(&text, dhcp_xid >> (24U - 8U * i)); }
    text_char(&text, 0U); text_char(&text, 0U); text_char(&text, 0x80U); /* ask for a broadcast answer */
    while (text.count < 28U) { text_char(&text, 0U); }
    for (uint32_t i = 0U; i < 6U; ++i) { text_char(&text, mac[i]); }
    while (text.count < 236U) { text_char(&text, 0U); }
    text_char(&text, 99U); text_char(&text, 130U); text_char(&text, 83U); text_char(&text, 99U);
    text_char(&text, 53U); text_char(&text, 1U); text_char(&text, type);
    if (type == 3U) {
        text_char(&text, 50U); text_char(&text, 4U);
        for (uint32_t i = 0U; i < 4U; ++i) { text_char(&text, offered[i]); }
        text_char(&text, 54U); text_char(&text, 4U);
        for (uint32_t i = 0U; i < 4U; ++i) { text_char(&text, server[i]); }
    }
    text_char(&text, 12U); text_char(&text, 10U); text_str(&text, "gsafe-test");
    text_char(&text, 55U); text_char(&text, 2U); text_char(&text, 1U); text_char(&text, 3U);
    text_char(&text, 255U);
    while (text.count < 300U) { text_char(&text, 0U); }
    w5500_put_bytes(w5500_reg(DHCP_SOCKET), SN_DIPR, broadcast, 4U);
    w5500_put16(w5500_reg(DHCP_SOCKET), SN_DPORT, 67U);
    /* One SEND is one datagram, so write all bytes first. */
    uint32_t pointer = w5500_get16(w5500_reg(DHCP_SOCKET), SN_TX_WR);
    w5500_frame(DHCP_SOCKET * 4U + 2U, pointer, 1U, packet, text.count);
    w5500_put16(w5500_reg(DHCP_SOCKET), SN_TX_WR, pointer + text.count);
    w5500_command(DHCP_SOCKET, CR_SEND);
    dhcp_requesting = type == 3U;
    dhcp_sent = hal_ms();
}

static void dhcp_receive(void) {
    uint32_t available = w5500_stable16(DHCP_SOCKET, SN_RX_RSR), head[8];
    if (available < 8U) { return; }
    uint32_t pointer = w5500_get16(w5500_reg(DHCP_SOCKET), SN_RX_RD);
    w5500_frame(DHCP_SOCKET * 4U + 3U, pointer, 0U, head, 8U);
    uint32_t size = (head[6] << 8) | head[7];
    uint32_t count = size < 600U ? size : 600U;
    if (size != 0U && size + 8U <= available) { w5500_frame(DHCP_SOCKET * 4U + 3U, pointer + 8U, 0U, packet, count); }
    else { count = 0U; size = available - 8U; }
    w5500_put16(w5500_reg(DHCP_SOCKET), SN_RX_RD, pointer + 8U + size);
    w5500_command(DHCP_SOCKET, CR_RECV);

    uint32_t xid = count < 240U ? 0U : (packet[4] << 24) | (packet[5] << 16) | (packet[6] << 8) | packet[7];
    if (count < 240U || packet[0] != 2U || xid != dhcp_xid || packet[236] != 99U || packet[237] != 130U) { return; }
    uint32_t type = 0U, mask[4] = STATIC_MASK, gateway[4] = {0U}, from[4] = {0U}, lease = 3600U;
    for (uint32_t i = 240U; i + 1U < count && packet[i] != 255U;) {
        if (packet[i] == 0U) { ++i; continue; }
        uint32_t code = packet[i], length = packet[i + 1U], *target = NULL;
        i += 2U;
        if (i + length > count) { return; }
        if (code == 53U && length == 1U) { type = packet[i]; }
        if (length >= 4U) {
            if (code == 1U) { target = mask; }
            if (code == 3U) { target = gateway; }
            if (code == 54U) { target = from; }
            if (code == 51U) {
                lease = (packet[i] << 24) | (packet[i + 1U] << 16) | (packet[i + 2U] << 8) | packet[i + 3U];
            }
            for (uint32_t j = 0U; target != NULL && j < 4U; ++j) { target[j] = packet[i + j]; }
        }
        i += length;
    }
    if (type == 2U && dhcp_requesting == 0U) {
        for (uint32_t i = 0U; i < 4U; ++i) { offered[i] = packet[16U + i]; server[i] = from[i]; }
        dhcp_send(3U);
    } else if (type == 5U && dhcp_requesting != 0U) {
        for (uint32_t i = 0U; i < 4U; ++i) { offered[i] = packet[16U + i]; }
        apply_ip(offered, mask, gateway, 1U);
        dhcp_requesting = 0U;
        lease_at = hal_ms();
        lease_s = lease < 10U ? 10U : lease > 2000000U ? 2000000U : lease; /* fits in 32 bits as ms */
    } else if (type == 6U && dhcp_requesting != 0U) {
        dhcp_requesting = 0U; /* refused: discover again */
        if (info.dhcp == 1U) { drop_ip(); }
    }
}

static void dhcp_poll(void) {
    const uint32_t ip[4] = STATIC_IP, mask[4] = STATIC_MASK, gateway[4] = STATIC_GATEWAY;
    if (w5500_get8(w5500_reg(DHCP_SOCKET), SN_SR) != SR_UDP) {
        w5500_put8(w5500_reg(DHCP_SOCKET), 0U, 0x02U); /* UDP */
        w5500_put16(w5500_reg(DHCP_SOCKET), SN_PORT, 68U);
        w5500_command(DHCP_SOCKET, CR_OPEN);
        return;
    }
    dhcp_receive();
    uint32_t now = hal_ms();
    if (info.link == 0U) { return; }
    if (info.dhcp == 1U) {
        uint32_t retry = lease_s < 240U ? lease_s * 250U : 60000U;
        if (now - lease_at >= lease_s * 1000U) {
            drop_ip();
        } else if (now - lease_at >= lease_s * 500U && now - dhcp_sent >= retry) { /* renew from half on */
            dhcp_send(3U);
        }
        return;
    }
    if (info.dhcp == 0U && now - link_at >= DHCP_WAIT_MS) { apply_ip(ip, mask, gateway, 2U); }
    if (now - dhcp_sent >= (info.dhcp == 2U ? 30000U : DHCP_RETRY_MS)) {
        dhcp_xid = dhcp_xid * 1664525U + 1013904223U + now;
        dhcp_send(1U);
    }
}

/* ---- */
void net_init(void) {
    hal_eth_reset(1U);
    hal_wait_ms(2U);
    hal_eth_reset(0U);
    hal_wait_ms(200U);
    info.version = w5500_get8(0U, 0x0039U);
    printf("%s W5500 VERSIONR=0x%02lX (expected 0x04)\n", info.version == 4U ? "[PASS]" : "[FAIL]", (unsigned long)info.version);
    w5500_put_bytes(0U, 0x0009U, mac, 6U);
    dhcp_sent = hal_ms() - DHCP_RETRY_MS;
}

const net_info_t *net_info(void) { return &info; }

void net_poll(void) {
    uint32_t now = hal_ms();
    if (now - link_checked >= 200U) {
        link_checked = now;
        info.version = w5500_get8(0U, 0x0039U);
        uint32_t link = info.version == 4U ? w5500_get8(0U, 0x002EU) & 1U : 0U;
        if (link != info.link) {
            info.link = link;
            printf("[LINK] %s\n", link != 0U ? "UP" : "DOWN");
            if (link != 0U) { /* maybe another network: ask again */
                link_at = now;
                info.dhcp = 0U;
                dhcp_requesting = 0U;
                dhcp_sent = now - DHCP_RETRY_MS;
            }
        }
    }
    if (info.version != 4U) { return; }
    dhcp_poll();
    mqtt_poll(info.dhcp != 0U && info.link != 0U);
    for (uint32_t s = 0U; s < HTTP_SOCKETS; ++s) { http_poll(s); }
}
