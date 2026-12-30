/**
 * @file mqtt.c
 * @brief MQTT 3.1.1 client, QoS 0, on W5500 socket 6.
 */
#include "mqtt.h"
#include "app.h"
#include "hal.h"
#include "text.h"
#include "w5500.h"

#define SOCKET 6U
#define KEEPALIVE_S 20U
#define RETRY_MS 3000U
#define PACKET_MAX 1024U

enum { OFF, CONNECTING, WAIT_CONNACK, READY };

static uint32_t broker[4], broker_port, board_id = 1U;
static uint32_t phase, phase_at, last_rx, last_state, local_port = 40000U, echo = 0xFFFFFFFFU;
static uint32_t body[PACKET_MAX], packet[PACKET_MAX + 4U];

void mqtt_config(const uint32_t *ip, uint32_t port, uint32_t id) {
    for (uint32_t i = 0U; i < 4U; ++i) { broker[i] = ip[i]; }
    broker_port = port;
    board_id = id;
    w5500_command(SOCKET, CR_CLOSE);
    phase = OFF;
    phase_at = hal_ms() - RETRY_MS;
}

uint32_t mqtt_connected(void) { return phase == READY; }
uint32_t mqtt_echo(void) { return echo; }
const uint32_t *mqtt_ip(void) { return broker; }
uint32_t mqtt_port(void) { return broker_port; }
uint32_t mqtt_id(void) { return board_id; }

static void drop(void) {
    w5500_command(SOCKET, CR_CLOSE);
    phase = OFF;
    phase_at = hal_ms();
}

static uint32_t send_packet(uint32_t type, const text_t *text) {
    text_t out = {packet, 0U, PACKET_MAX + 4U};
    uint32_t length = text->count;
    text_char(&out, type);
    do {
        uint32_t digit = length % 128U;
        length /= 128U;
        text_char(&out, length != 0U ? digit | 128U : digit);
    } while (length != 0U);
    for (uint32_t i = 0U; i < text->count; ++i) { text_char(&out, text->data[i]); }
    if (w5500_send_words(SOCKET, packet, out.count) == 0U) {
        drop();
        return 0U;
    }
    return 1U;
}

static void topic(text_t *text, const char *name) {
    uint32_t start = text->count;
    text_char(text, 0U);
    text_char(text, 0U);
    text_str(text, "gsafe/");
    text_num(text, board_id);
    text_str(text, name);
    text->data[start + 1U] = text->count - start - 2U;
}

static void send_connect(void) {
    text_t text = {body, 0U, PACKET_MAX};
    text_char(&text, 0U); text_char(&text, 4U); text_str(&text, "MQTT");
    text_char(&text, 4U); text_char(&text, 2U); /* 3.1.1, clean session */
    text_char(&text, 0U); text_char(&text, KEEPALIVE_S);
    text_char(&text, 0U); text_char(&text, 0U);
    text_str(&text, "gsafe-");
    text_num(&text, board_id);
    body[11] = text.count - 12U;
    (void)send_packet(0x10U, &text);
}

static void send_subscribe(void) {
    text_t text = {body, 0U, PACKET_MAX};
    text_char(&text, 0U); text_char(&text, 1U);
    topic(&text, "/cmd");
    text_char(&text, 0U);
    topic(&text, "/event"); /* our own events come back: proof that the broker got them */
    text_char(&text, 0U);
    (void)send_packet(0x82U, &text);
}

uint32_t mqtt_event(const char *name, uint32_t number) {
    if (phase != READY) { return 0U; }
    text_t text = {body, 0U, PACKET_MAX};
    topic(&text, "/event");
    text_str(&text, name);
    text_char(&text, ' ');
    text_num(&text, number);
    return send_packet(0x30U, &text);
}

static void on_publish(uint32_t start, uint32_t end, uint32_t flags) {
    if (end - start < 2U) { return; }
    uint32_t payload = start + 2U + ((packet[start] << 8) | packet[start + 1U]);
    if ((flags & 6U) != 0U) { payload += 2U; } /* packet id of QoS 1 and 2 */
    if (payload > end) { return; }
    if (text_find(packet, payload, start, "/cmd") != 0U) {
        (void)app_command(&packet[payload], end - payload);
    } else if (text_find(packet, payload, start, "/event") != 0U) {
        uint32_t i = end, value = 0U, scale = 1U;
        for (; i > payload && packet[i - 1U] >= '0' && packet[i - 1U] <= '9'; --i, scale *= 10U) {
            value += (packet[i - 1U] - '0') * scale;
        }
        if (i != end) { echo = value; }
    }
}

/* Handle one complete packet; an incomplete one stays in the W5500. */
static void receive(void) {
    uint32_t count = w5500_stable16(SOCKET, SN_RX_RSR);
    if (count < 2U) { return; }
    if (count > PACKET_MAX) { count = PACKET_MAX; }
    uint32_t pointer = w5500_get16(w5500_reg(SOCKET), SN_RX_RD);
    w5500_frame(SOCKET * 4U + 3U, pointer, 0U, packet, count);
    uint32_t length = 0U, header = 1U, shift = 0U;
    do {
        if (header >= count) { return; }
        length |= (packet[header] & 127U) << shift;
        shift += 7U;
    } while ((packet[header++] & 128U) != 0U && shift < 28U);
    if (header + length > PACKET_MAX) { /* nothing we asked for is this long */
        drop();
        return;
    }
    if (header + length > count) { return; }
    w5500_put16(w5500_reg(SOCKET), SN_RX_RD, pointer + header + length);
    w5500_command(SOCKET, CR_RECV);
    last_rx = hal_ms();
    uint32_t type = packet[0] >> 4;
    if (type == 2U) {
        if (length < 2U || packet[header + 1U] != 0U) { drop(); return; }
        phase = READY;
        send_subscribe();
    } else if (type == 3U) {
        on_publish(header, header + length, packet[0]);
    }
}

void mqtt_poll(uint32_t network_ready) {
    uint32_t now = hal_ms();
    if (broker_port == 0U) { return; }
    if (network_ready == 0U) {
        if (phase != OFF) { drop(); }
        return;
    }
    if (phase == OFF) {
        if (now - phase_at < RETRY_MS) { return; }
        local_port = local_port < 60000U ? local_port + 1U : 40000U;
        w5500_put8(w5500_reg(SOCKET), 0U, 0x01U);
        w5500_put16(w5500_reg(SOCKET), SN_PORT, local_port);
        w5500_command(SOCKET, CR_OPEN);
        w5500_put_bytes(w5500_reg(SOCKET), SN_DIPR, broker, 4U);
        w5500_put16(w5500_reg(SOCKET), SN_DPORT, broker_port);
        w5500_command(SOCKET, CR_CONNECT);
        phase = CONNECTING;
        phase_at = now;
        return;
    }
    uint32_t state = w5500_get8(w5500_reg(SOCKET), SN_SR);
    if (phase == CONNECTING) {
        if (state == SR_ESTABLISHED) {
            phase = WAIT_CONNACK;
            last_rx = now;
            send_connect();
        } else if (state == SR_CLOSED || now - phase_at > 5000U) {
            drop();
        }
        return;
    }
    if (state != SR_ESTABLISHED || now - last_rx > KEEPALIVE_S * 1500U) {
        drop();
        return;
    }
    receive();
    if (phase == READY && now - last_state >= 5000U) {
        text_t text = {body, 0U, PACKET_MAX};
        last_state = now;
        topic(&text, "/state");
        app_summary_json(&text);
        (void)send_packet(0x30U, &text);
    }
    /* State messages get no answer, so ping on a timer to notice a dead broker. */
    static uint32_t last_ping;
    if (phase == READY && now - last_ping >= KEEPALIVE_S * 500U) {
        const text_t none = {body, 0U, 0U};
        last_ping = now;
        (void)send_packet(0xC0U, &none);
    }
}
