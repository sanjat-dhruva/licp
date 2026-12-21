/**
 * @file licp_mqtt_pub.c
 * @brief ChirpStack uplink forwarding over MQTT.
 * @ingroup net
 */
#include "licp/app/licp_mqtt_pub.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "licp/common/licp_base64.h"
#include "licp/common/licp_log.h"

/** Module tag used in log messages. */
static const char *TAG = "mqtt-pub";

/**
 * @brief Append formatted text to @p out at @p *k, failing once it no longer fits.
 * @return false if the text was cut.
 */
static bool append(char *out, size_t cap, size_t *k, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 4, 5)))
#endif
    ;

static bool append(char *out, size_t cap, size_t *k, const char *fmt, ...)
{
    if (*k >= cap) {
        return false;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *k, cap - *k, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *k) {
        return false;
    }
    *k += (size_t)n;
    return true;
}

/** @brief Divide a tenths value by 10, rounding half away from zero. */
static int round_tenths(int16_t x10)
{
    return (x10 >= 0) ? (x10 + 5) / 10 : -((-x10 + 5) / 10);
}

size_t licp_mqtt_pub_format_uplink(const licp_rx_frame_t *rx, const char *gateway_id, uint32_t uplink_id,
                                   char *out, size_t cap)
{
    if (rx == NULL || gateway_id == NULL || out == NULL || cap == 0u || rx->sf == 0u ||
        rx->len > LICP_FRAME_MAX_LEN) {
        return 0;
    }
    char phy[LICP_BASE64_LEN(LICP_FRAME_MAX_LEN)];
    (void)licp_base64_encode(rx->phy, rx->len, phy, sizeof(phy));
    const uint8_t ctx[4] = {(uint8_t)(rx->count_us >> 24), (uint8_t)(rx->count_us >> 16),
                            (uint8_t)(rx->count_us >> 8), (uint8_t)rx->count_us};
    char context[LICP_BASE64_LEN(4u)];
    (void)licp_base64_encode(ctx, sizeof(ctx), context, sizeof(context));
    unsigned cr = (rx->cr >= 1u && rx->cr <= 4u) ? 4u + rx->cr : 5u;
    unsigned bw = (rx->bw_hz != 0u) ? (unsigned)rx->bw_hz : 125000u;
    int snr_abs = (rx->snr_x10 < 0) ? -rx->snr_x10 : rx->snr_x10;

    size_t k = 0;
    bool ok = append(out, cap, &k,
                     "{\"phyPayload\":\"%s\","
                     "\"txInfo\":{\"frequency\":%u,\"modulation\":{\"lora\":{\"bandwidth\":%u,"
                     "\"spreadingFactor\":%u,\"codeRate\":\"CR_4_%u\"}}},",
                     phy, (unsigned)rx->freq_hz, bw, (unsigned)rx->sf, cr) &&
              append(out, cap, &k,
                     "\"rxInfo\":{\"gatewayId\":\"%s\",\"uplinkId\":%u,\"rssi\":%d,\"snr\":%s%d.%d,"
                     "\"channel\":%u,\"rfChain\":%u,\"context\":\"%s\",\"crcStatus\":\"CRC_OK\"}}",
                     gateway_id, (unsigned)uplink_id, round_tenths(rx->rssi_x10), (rx->snr_x10 < 0) ? "-" : "",
                     snr_abs / 10, snr_abs % 10, (unsigned)rx->if_chain, (unsigned)rx->rf_chain, context);
    if (!ok) {
        out[0] = '\0';
        return 0;
    }
    return k;
}

size_t licp_mqtt_pub_format_stats(const char *gateway_id, uint32_t rx_frames, char *out, size_t cap)
{
    if (gateway_id == NULL || out == NULL || cap == 0u) {
        return 0;
    }
    size_t k = 0;
    if (!append(out, cap, &k,
                "{\"gatewayId\":\"%s\",\"rxPacketsReceived\":%u,\"rxPacketsReceivedOk\":%u,"
                "\"txPacketsReceived\":0,\"txPacketsEmitted\":0}",
                gateway_id, (unsigned)rx_frames, (unsigned)rx_frames)) {
        out[0] = '\0';
        return 0;
    }
    return k;
}

licp_status_t licp_mqtt_pub_init(licp_mqtt_pub_t *p, const licp_config_t *cfg)
{
    if (p == NULL || cfg == NULL || strlen(cfg->gateway_id) != 16u || cfg->mqtt_topic_prefix[0] == '\0') {
        return LICP_ERR_PARAM;
    }
    memset(p, 0, sizeof(*p));
    memcpy(p->gateway_id, cfg->gateway_id, sizeof(p->gateway_id));
    int n1 = snprintf(p->topic_up, sizeof(p->topic_up), "%s/gateway/%s/event/up", cfg->mqtt_topic_prefix,
                      p->gateway_id);
    int n2 = snprintf(p->topic_stats, sizeof(p->topic_stats), "%s/gateway/%s/event/stats",
                      cfg->mqtt_topic_prefix, p->gateway_id);
    if (n1 < 0 || (size_t)n1 >= sizeof(p->topic_up) || n2 < 0 || (size_t)n2 >= sizeof(p->topic_stats)) {
        return LICP_ERR_PARAM;
    }
    char client_id[LICP_MQTT_CLIENT_ID_LEN];
    (void)snprintf(client_id, sizeof(client_id), "licpd-%s", p->gateway_id);
    licp_status_t st = licp_mqtt_init(&p->mqtt, cfg->mqtt_host, cfg->mqtt_port, client_id,
                                      (uint16_t)LICP_MQTT_PUB_KEEPALIVE_S);
    if (st != LICP_OK) {
        return st;
    }
    p->next_stats_ms = 0; /* first statistics message as soon as the session is up */
    return LICP_OK;
}

void licp_mqtt_pub_hook(licp_rx_outcome_t outcome, const licp_frame_t *f, const licp_device_t *d,
                        const licp_rx_frame_t *rx, void *user)
{
    (void)f;
    (void)d;
    licp_mqtt_pub_t *p = (licp_mqtt_pub_t *)user;
    if (p == NULL || rx == NULL || outcome == LICP_RX_COLLISION) {
        return;
    }
    p->rx_seen++;
    if (outcome != LICP_RX_ACCEPTED) {
        return;
    }
    if (rx->sf == 0u) {
        p->skipped++;
        return;
    }
    char json[LICP_MQTT_PUB_JSON_LEN];
    size_t n = licp_mqtt_pub_format_uplink(rx, p->gateway_id, p->uplink_id + 1u, json, sizeof(json));
    if (n == 0u) {
        p->lost++;
        return;
    }
    if (licp_mqtt_publish(&p->mqtt, p->topic_up, (const uint8_t *)json, n, p->now_ms) == LICP_OK) {
        p->uplink_id++;
        p->forwarded++;
        LICP_LOGD(TAG, "uplink %u forwarded (%zu bytes)", (unsigned)p->uplink_id, n);
    } else {
        p->lost++;
    }
}

void licp_mqtt_pub_poll(licp_mqtt_pub_t *p, uint64_t now_ms)
{
    if (p == NULL) {
        return;
    }
    p->now_ms = now_ms;
    licp_mqtt_poll(&p->mqtt, now_ms);
    if (!licp_mqtt_is_up(&p->mqtt)) {
        return;
    }
    if (p->lost != p->lost_logged) {
        LICP_LOGW(TAG, "%u accepted frames not forwarded so far (no broker session); they are in the frame store",
                  (unsigned)p->lost);
        p->lost_logged = p->lost;
    }
    if (now_ms >= p->next_stats_ms) {
        char json[256];
        size_t n = licp_mqtt_pub_format_stats(p->gateway_id, p->rx_seen, json, sizeof(json));
        if (n > 0u && licp_mqtt_publish(&p->mqtt, p->topic_stats, (const uint8_t *)json, n, now_ms) == LICP_OK) {
            p->rx_seen = 0;
        }
        p->next_stats_ms = now_ms + LICP_MQTT_PUB_STATS_MS;
    }
}

void licp_mqtt_pub_close(licp_mqtt_pub_t *p)
{
    if (p != NULL) {
        licp_mqtt_close(&p->mqtt);
    }
}
