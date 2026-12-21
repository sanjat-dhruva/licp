/**
 * @file licp_mqtt.c
 * @brief Minimal non-blocking MQTT 3.1.1 publisher.
 * @ingroup net
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /**< For SOCK_NONBLOCK, SOCK_CLOEXEC and MSG_NOSIGNAL. */
#endif
#include "licp/net/licp_mqtt.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "licp/common/licp_log.h"

/** Module tag used in log messages. */
static const char *TAG = "mqtt";

/* MQTT 3.1.1 control packet types (first byte, flags included). */
#define PKT_CONNECT    0x10u /**< CONNECT. */
#define PKT_CONNACK    0x20u /**< CONNACK. */
#define PKT_PUBLISH_Q0 0x30u /**< PUBLISH, QoS 0, no DUP, no RETAIN. */
#define PKT_PINGREQ    0xC0u /**< PINGREQ. */
#define PKT_PINGRESP   0xD0u /**< PINGRESP. */
#define PKT_DISCONNECT 0xE0u /**< DISCONNECT. */

/**
 * @brief Write the MQTT "remaining length" variable-length integer.
 * @param out Destination (at least 4 bytes).
 * @param n   Value, below 268 435 456.
 * @return Bytes written (1 to 4).
 */
static size_t put_remaining_length(uint8_t *out, size_t n)
{
    size_t k = 0;
    do {
        uint8_t b = (uint8_t)(n % 128u);
        n /= 128u;
        if (n > 0u) {
            b |= 0x80u;
        }
        out[k++] = b;
    } while (n > 0u && k < 4u);
    return k;
}

/** @brief Bytes taken by the remaining-length field for @p n. */
static size_t remaining_length_size(size_t n)
{
    return (n < 128u) ? 1u : (n < 16384u) ? 2u : (n < 2097152u) ? 3u : 4u;
}

/** @brief Close the socket and clear the buffers (no state change, no counters). */
static void drop_socket(licp_mqtt_t *m)
{
    if (m->fd >= 0) {
        (void)close(m->fd);
    }
    m->fd = -1;
    m->rx_len = 0;
    m->tx_len = 0;
    m->ping_ms = 0;
}

/**
 * @brief End the connection after an error and schedule the next attempt.
 * @param m      Client.
 * @param now_ms Current time.
 * @param why    Short reason for the log.
 */
static void fail(licp_mqtt_t *m, uint64_t now_ms, const char *why)
{
    if (m->state == LICP_MQTT_UP) {
        LICP_LOGW(TAG, "connection to %s:%u lost (%s); retrying every %u s", m->host, (unsigned)m->port, why,
                  (unsigned)(LICP_MQTT_RETRY_MS / 1000u));
    } else if (!m->quiet) {
        LICP_LOGW(TAG, "cannot connect to %s:%u (%s); retrying every %u s", m->host, (unsigned)m->port, why,
                  (unsigned)(LICP_MQTT_RETRY_MS / 1000u));
    } else {
        LICP_LOGD(TAG, "connect to %s:%u failed (%s)", m->host, (unsigned)m->port, why);
    }
    m->quiet = true;
    drop_socket(m);
    m->state = LICP_MQTT_DOWN;
    m->state_ms = now_ms;
    m->retry_ms = now_ms + LICP_MQTT_RETRY_MS;
    m->st.failures++;
}

/** @brief Append raw bytes to the send buffer. @return false if they do not fit. */
static bool queue(licp_mqtt_t *m, const uint8_t *p, size_t n)
{
    if (n > sizeof(m->tx) - m->tx_len) {
        return false;
    }
    memcpy(m->tx + m->tx_len, p, n);
    m->tx_len += n;
    return true;
}

/** @brief Write as much of the send buffer as the socket takes now. */
static void flush(licp_mqtt_t *m, uint64_t now_ms)
{
    while (m->fd >= 0 && m->tx_len > 0u) {
        ssize_t w = send(m->fd, m->tx, m->tx_len, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (w > 0) {
            memmove(m->tx, m->tx + w, m->tx_len - (size_t)w);
            m->tx_len -= (size_t)w;
            m->last_tx_ms = now_ms;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        } else {
            fail(m, now_ms, (w < 0) ? strerror(errno) : "send returned 0");
            return;
        }
    }
}

/** @brief Queue the CONNECT packet and wait for CONNACK. */
static void send_connect(licp_mqtt_t *m, uint64_t now_ms)
{
    size_t id_len = strlen(m->client_id);
    size_t rem = 10u + 2u + id_len; /* variable header + client identifier */
    uint8_t pkt[5u + 12u + LICP_MQTT_CLIENT_ID_LEN];
    size_t k = 0;
    pkt[k++] = PKT_CONNECT;
    k += put_remaining_length(&pkt[k], rem);
    static const uint8_t vh[7] = {0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04}; /* protocol name, level 4 = 3.1.1 */
    memcpy(&pkt[k], vh, sizeof(vh));
    k += sizeof(vh);
    pkt[k++] = 0x02; /* connect flags: clean session */
    uint32_t ka_s = m->keepalive_ms / 1000u;
    pkt[k++] = (uint8_t)(ka_s >> 8);
    pkt[k++] = (uint8_t)ka_s;
    pkt[k++] = (uint8_t)(id_len >> 8);
    pkt[k++] = (uint8_t)id_len;
    memcpy(&pkt[k], m->client_id, id_len);
    k += id_len;
    m->tx_len = 0;
    (void)queue(m, pkt, k);
    m->state = LICP_MQTT_WAIT_CONNACK;
    m->state_ms = now_ms;
    flush(m, now_ms);
}

/** @brief Open a non-blocking socket and start connecting to the broker. */
static void start_connect(licp_mqtt_t *m, uint64_t now_ms)
{
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    memset(&ss, 0, sizeof(ss));
    struct sockaddr_in *a4 = (struct sockaddr_in *)&ss;
    struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&ss;
    if (inet_pton(AF_INET, m->host, &a4->sin_addr) == 1) {
        a4->sin_family = AF_INET;
        a4->sin_port = htons(m->port);
        sl = sizeof(*a4);
    } else if (inet_pton(AF_INET6, m->host, &a6->sin6_addr) == 1) {
        a6->sin6_family = AF_INET6;
        a6->sin6_port = htons(m->port);
        sl = sizeof(*a6);
    } else {
        fail(m, now_ms, "not a numeric address");
        return;
    }
    m->fd = socket(ss.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m->fd < 0) {
        fail(m, now_ms, strerror(errno));
        return;
    }
    m->state_ms = now_ms;
    if (connect(m->fd, (struct sockaddr *)&ss, sl) == 0) {
        send_connect(m, now_ms);
    } else if (errno == EINPROGRESS || errno == EINTR) {
        m->state = LICP_MQTT_TCP_CONNECTING;
    } else {
        fail(m, now_ms, strerror(errno));
    }
}

/** @brief Finish a background TCP connect once the socket is writable. */
static void check_connected(licp_mqtt_t *m, uint64_t now_ms)
{
    struct pollfd p = {m->fd, POLLOUT, 0};
    int r = poll(&p, 1, 0);
    if (r == 0) {
        if (now_ms - m->state_ms > LICP_MQTT_CONNECT_TIMEOUT_MS) {
            fail(m, now_ms, "connect timed out");
        }
        return;
    }
    int err = 0;
    socklen_t el = sizeof(err);
    if (r < 0 || getsockopt(m->fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0) {
        fail(m, now_ms, strerror(errno));
        return;
    }
    if (err != 0) {
        fail(m, now_ms, strerror(err));
        return;
    }
    send_connect(m, now_ms);
}

/**
 * @brief Act on one complete packet from the broker.
 * @return false if the connection was ended.
 */
static bool handle_packet(licp_mqtt_t *m, uint8_t type, const uint8_t *body, size_t len, uint64_t now_ms)
{
    switch (type & 0xF0u) {
    case PKT_CONNACK:
        if (m->state != LICP_MQTT_WAIT_CONNACK || len != 2u) {
            fail(m, now_ms, "unexpected CONNACK");
            return false;
        }
        if (body[1] != 0u) {
            char why[32];
            (void)snprintf(why, sizeof(why), "CONNACK return code %u", (unsigned)body[1]);
            fail(m, now_ms, why);
            return false;
        }
        m->state = LICP_MQTT_UP;
        m->state_ms = now_ms;
        m->ping_ms = 0;
        m->quiet = false;
        m->st.connects++;
        LICP_LOGI(TAG, "connected to %s:%u as %s", m->host, (unsigned)m->port, m->client_id);
        return true;
    case PKT_PINGRESP:
        m->ping_ms = 0;
        return true;
    default:
        return true; /* nothing else is expected from a publish-only session; ignore it */
    }
}

/** @brief Read what the broker sent and handle every complete packet. */
static void read_input(licp_mqtt_t *m, uint64_t now_ms)
{
    for (;;) {
        if (m->rx_len == sizeof(m->rx)) {
            fail(m, now_ms, "oversized packet from broker");
            return;
        }
        ssize_t r = recv(m->fd, m->rx + m->rx_len, sizeof(m->rx) - m->rx_len, MSG_DONTWAIT);
        if (r == 0) {
            fail(m, now_ms, "closed by broker");
            return;
        }
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            fail(m, now_ms, strerror(errno));
            return;
        }
        m->rx_len += (size_t)r;
    }
    /* Parse complete packets: type(1) remaining-length(1..4) body. */
    size_t off = 0;
    while (m->rx_len - off >= 2u) {
        size_t len = 0, mult = 1, i = 1;
        bool done = false;
        while (i < 5u && off + i < m->rx_len) {
            uint8_t b = m->rx[off + i];
            len += (size_t)(b & 0x7Fu) * mult;
            mult *= 128u;
            ++i;
            if ((b & 0x80u) == 0u) {
                done = true;
                break;
            }
        }
        if (!done) {
            if (i >= 5u) {
                fail(m, now_ms, "bad remaining length");
                return;
            }
            break; /* length field incomplete */
        }
        if (len > sizeof(m->rx) - i) {
            fail(m, now_ms, "oversized packet from broker");
            return;
        }
        if (m->rx_len - off < i + len) {
            break; /* body incomplete */
        }
        if (!handle_packet(m, m->rx[off], &m->rx[off + i], len, now_ms)) {
            return;
        }
        off += i + len;
    }
    memmove(m->rx, m->rx + off, m->rx_len - off);
    m->rx_len -= off;
}

licp_status_t licp_mqtt_init(licp_mqtt_t *m, const char *host, uint16_t port, const char *client_id,
                             uint16_t keepalive_s)
{
    if (m == NULL || host == NULL || client_id == NULL || port == 0u || keepalive_s == 0u ||
        strlen(host) == 0u || strlen(host) >= sizeof(m->host) || strlen(client_id) == 0u ||
        strlen(client_id) >= sizeof(m->client_id)) {
        return LICP_ERR_PARAM;
    }
    memset(m, 0, sizeof(*m));
    memcpy(m->host, host, strlen(host) + 1u);
    memcpy(m->client_id, client_id, strlen(client_id) + 1u);
    m->port = port;
    m->keepalive_ms = (uint32_t)keepalive_s * 1000u;
    m->fd = -1;
    m->state = LICP_MQTT_DOWN;
    return LICP_OK;
}

void licp_mqtt_poll(licp_mqtt_t *m, uint64_t now_ms)
{
    if (m == NULL) {
        return;
    }
    switch (m->state) {
    case LICP_MQTT_DOWN:
        if (now_ms >= m->retry_ms) {
            start_connect(m, now_ms);
        }
        break;
    case LICP_MQTT_TCP_CONNECTING:
        check_connected(m, now_ms);
        break;
    case LICP_MQTT_WAIT_CONNACK:
        read_input(m, now_ms);
        if (m->state == LICP_MQTT_WAIT_CONNACK && now_ms - m->state_ms > LICP_MQTT_CONNECT_TIMEOUT_MS) {
            fail(m, now_ms, "no CONNACK");
        }
        break;
    case LICP_MQTT_UP:
        read_input(m, now_ms);
        if (m->state != LICP_MQTT_UP) {
            break;
        }
        if (m->ping_ms != 0u && now_ms - m->ping_ms > m->keepalive_ms) {
            fail(m, now_ms, "no PINGRESP");
            break;
        }
        if (m->ping_ms == 0u && now_ms - m->last_tx_ms >= m->keepalive_ms / 2u) {
            static const uint8_t ping[2] = {PKT_PINGREQ, 0x00};
            if (queue(m, ping, sizeof(ping))) {
                m->ping_ms = (now_ms == 0u) ? 1u : now_ms;
            }
        }
        break;
    }
    if (m->state == LICP_MQTT_WAIT_CONNACK || m->state == LICP_MQTT_UP) {
        flush(m, now_ms);
    }
}

licp_status_t licp_mqtt_publish(licp_mqtt_t *m, const char *topic, const uint8_t *payload, size_t len,
                                uint64_t now_ms)
{
    if (m == NULL || topic == NULL || (payload == NULL && len > 0u)) {
        return LICP_ERR_PARAM;
    }
    size_t tlen = strlen(topic);
    if (tlen == 0u || tlen > 65535u) {
        return LICP_ERR_PARAM;
    }
    if (m->state != LICP_MQTT_UP) {
        m->st.lost++;
        return LICP_ERR_STATE;
    }
    size_t rem = 2u + tlen + len;
    size_t total = 1u + remaining_length_size(rem) + rem;
    if (total > sizeof(m->tx) - m->tx_len) {
        m->st.lost++;
        return LICP_ERR_FULL;
    }
    uint8_t hdr[1u + 4u + 2u];
    size_t k = 0;
    hdr[k++] = PKT_PUBLISH_Q0;
    k += put_remaining_length(&hdr[k], rem);
    hdr[k++] = (uint8_t)(tlen >> 8);
    hdr[k++] = (uint8_t)tlen;
    (void)queue(m, hdr, k);
    (void)queue(m, (const uint8_t *)topic, tlen);
    if (len > 0u) {
        (void)queue(m, payload, len);
    }
    m->st.published++;
    flush(m, now_ms);
    return LICP_OK;
}

bool licp_mqtt_is_up(const licp_mqtt_t *m)
{
    return m != NULL && m->state == LICP_MQTT_UP;
}

void licp_mqtt_get_stats(const licp_mqtt_t *m, licp_mqtt_stats_t *st)
{
    if (m != NULL && st != NULL) {
        *st = m->st;
    }
}

void licp_mqtt_close(licp_mqtt_t *m)
{
    if (m == NULL) {
        return;
    }
    if (m->state == LICP_MQTT_UP && m->fd >= 0) {
        static const uint8_t bye[2] = {PKT_DISCONNECT, 0x00};
        if (queue(m, bye, sizeof(bye))) {
            (void)send(m->fd, m->tx, m->tx_len, MSG_DONTWAIT | MSG_NOSIGNAL);
        }
    }
    drop_socket(m);
    m->state = LICP_MQTT_DOWN;
}
