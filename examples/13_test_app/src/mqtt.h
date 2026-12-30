/**
 * @file mqtt.h
 * @brief MQTT 3.1.1 client, QoS 0, on W5500 socket 6.
 *
 * Publishes gsafe/<id>/state (every 5 s) and gsafe/<id>/event; <id> comes from mqtt_config().
 * Obeys gsafe/<id>/cmd, same text as POST /api/cmd.
 */
#ifndef MQTT_H
#define MQTT_H
#include <stdint.h>

void mqtt_config(const uint32_t *ip, uint32_t port, uint32_t id);
void mqtt_poll(uint32_t network_ready);
uint32_t mqtt_connected(void);
/** Publish number on gsafe/<id>/event as "name number"; returns 1 when it was sent. */
uint32_t mqtt_event(const char *name, uint32_t number);
/** Number from the last event that the broker sent back to us, or 0xFFFFFFFF. */
uint32_t mqtt_echo(void);
const uint32_t *mqtt_ip(void);
uint32_t mqtt_port(void);
uint32_t mqtt_id(void);
#endif
