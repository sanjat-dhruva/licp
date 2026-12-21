/**
 * @file licp_mqtt.h
 * @brief Minimal MQTT 3.1.1 client: publish only, QoS 0, never blocks.
 *
 * Enough MQTT to forward frames to a network server's broker (ChirpStack's
 * Mosquitto) without an external library:
 *  - CONNECT (clean session, no user name), CONNACK;
 *  - PUBLISH at QoS 0;
 *  - PINGREQ / PINGRESP keepalive;
 *  - DISCONNECT on close.
 *
 * Every call returns at once. The socket is non-blocking, the connection is
 * made in the background by ::licp_mqtt_poll, and a lost or refused
 * connection is retried every ::LICP_MQTT_RETRY_MS. A publish made while there
 * is no session, or that does not fit in the send buffer, is dropped and
 * counted in ::licp_mqtt_stats_t::lost. The caller passes the time (a
 * monotonic clock in milliseconds) to every call, which keeps the module
 * testable and independent of the navigation clock.
 *
 * The broker address must be a numeric IPv4 or IPv6 address, because name
 * resolution can block.
 *
 * @ingroup net
 */
#ifndef LICP_NET_MQTT_H
#define LICP_NET_MQTT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "licp/common/licp_status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup net Network forwarding
 * @brief MQTT client and forwarding of frames to a LoRaWAN network server.
 * @{
 */

#define LICP_MQTT_TX_BUF             8192u /**< Send buffer: packets waiting for the socket. */
#define LICP_MQTT_RX_BUF             256u  /**< Receive buffer: the broker only sends short replies. */
#define LICP_MQTT_RETRY_MS           5000u /**< Wait between connection attempts. */
#define LICP_MQTT_CONNECT_TIMEOUT_MS 5000u /**< Limit for TCP connect plus CONNACK. */
#define LICP_MQTT_HOST_LEN           64u   /**< Longest broker address, including the NUL. */
#define LICP_MQTT_CLIENT_ID_LEN      24u   /**< Longest client identifier (MQTT 3.1.1 limit 23), including the NUL. */

/** @brief Connection state. */
typedef enum {
    LICP_MQTT_DOWN = 0,        /**< No connection; the next attempt is due at the retry time. */
    LICP_MQTT_TCP_CONNECTING,  /**< TCP connect in progress. */
    LICP_MQTT_WAIT_CONNACK,    /**< CONNECT sent, waiting for the broker's CONNACK. */
    LICP_MQTT_UP               /**< Session established: publishes are sent. */
} licp_mqtt_state_t;

/** @brief Counters since ::licp_mqtt_init. */
typedef struct {
    uint32_t connects;  /**< Sessions established (CONNACK accepted). */
    uint32_t failures;  /**< Connection attempts that failed plus sessions lost. */
    uint32_t published; /**< PUBLISH packets queued on a live session. */
    uint32_t lost;      /**< Publishes dropped: no session or send buffer full. */
} licp_mqtt_stats_t;

/** @brief Client state. Treat as opaque; read it through the functions below. */
typedef struct {
    char              host[LICP_MQTT_HOST_LEN];           /**< Broker address (numeric). */
    uint16_t          port;                               /**< Broker port. */
    char              client_id[LICP_MQTT_CLIENT_ID_LEN]; /**< MQTT client identifier. */
    uint32_t          keepalive_ms;                       /**< Keepalive interval sent in CONNECT. */
    int               fd;                                 /**< Socket, -1 when down. */
    licp_mqtt_state_t state;                              /**< Connection state. */
    uint64_t          state_ms;                           /**< When the current state was entered. */
    uint64_t          retry_ms;                           /**< Earliest time of the next connection attempt. */
    uint64_t          last_tx_ms;                         /**< Last time bytes were written to the socket. */
    uint64_t          ping_ms;                            /**< When the outstanding PINGREQ was sent (0 = none). */
    bool              quiet;                              /**< A connection failure was already logged. */
    size_t            rx_len;                             /**< Bytes in @ref rx. */
    size_t            tx_len;                             /**< Bytes in @ref tx. */
    licp_mqtt_stats_t st;                                 /**< Counters. */
    uint8_t           rx[LICP_MQTT_RX_BUF];               /**< Received bytes not yet parsed. */
    uint8_t           tx[LICP_MQTT_TX_BUF];               /**< Queued bytes not yet written. */
} licp_mqtt_t;

/**
 * @brief Prepare a client. No connection is made until ::licp_mqtt_poll.
 * @param m           Client.
 * @param host        Broker address, numeric IPv4 or IPv6.
 * @param port        Broker port (non-zero).
 * @param client_id   Client identifier, 1 to 23 characters.
 * @param keepalive_s Keepalive in seconds (1 to 65535); a PINGREQ is sent after
 *                    half of it without traffic, and the session is dropped if
 *                    no PINGRESP arrives within a full interval.
 * @return ::LICP_OK or ::LICP_ERR_PARAM.
 */
licp_status_t licp_mqtt_init(licp_mqtt_t *m, const char *host, uint16_t port, const char *client_id,
                             uint16_t keepalive_s);

/**
 * @brief Do the client's work: connect or reconnect, read the broker's replies,
 *        send keepalives and queued bytes. Never blocks. Call it every main-loop pass.
 * @param m      Client.
 * @param now_ms Monotonic time in milliseconds.
 */
void licp_mqtt_poll(licp_mqtt_t *m, uint64_t now_ms);

/**
 * @brief Publish at QoS 0 (fire and forget). Never blocks.
 * @param m       Client.
 * @param topic   Topic, 1 to 65535 bytes.
 * @param payload Message bytes (may be NULL when @p len is 0).
 * @param len     Message length.
 * @param now_ms  Monotonic time in milliseconds.
 * @return ::LICP_OK when queued on a live session; ::LICP_ERR_STATE with no
 *         session or ::LICP_ERR_FULL when the send buffer is full (both counted
 *         as lost); ::LICP_ERR_PARAM for a bad argument.
 */
licp_status_t licp_mqtt_publish(licp_mqtt_t *m, const char *topic, const uint8_t *payload, size_t len,
                                uint64_t now_ms);

/** @brief True when a session is established. */
bool licp_mqtt_is_up(const licp_mqtt_t *m);

/** @brief Copy the counters. */
void licp_mqtt_get_stats(const licp_mqtt_t *m, licp_mqtt_stats_t *st);

/** @brief Send DISCONNECT if a session is up (best effort) and close the socket. */
void licp_mqtt_close(licp_mqtt_t *m);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* LICP_NET_MQTT_H */
