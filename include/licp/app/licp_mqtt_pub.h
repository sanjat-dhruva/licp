/**
 * @file licp_mqtt_pub.h
 * @brief Forward accepted frames to a ChirpStack v4 network server over MQTT.
 *
 * To ChirpStack, LICPD then looks like an ordinary gateway: the publisher is a
 * pipeline hook that turns every accepted chirp frame into ChirpStack's
 * gateway uplink message (JSON form of `gw.UplinkFrame`) and publishes it on
 * @verbatim
 *   <prefix>/gateway/<gateway_id>/event/up       (one message per accepted frame)
 *   <prefix>/gateway/<gateway_id>/event/stats    (every LICP_MQTT_PUB_STATS_MS)
 * @endverbatim
 * where the prefix is ChirpStack's region ID (for example `in865`). ChirpStack
 * detects JSON or Protobuf by itself, so no Gateway Bridge is needed.
 *
 * Only frames that passed LICPD's checks are forwarded, and only those with
 * chirp details (spreading factor known, that is from the SX1302 back-end).
 * Messages carry no reception time, because the board clock may be wrong on
 * the bench; ChirpStack then uses its own receive time.
 *
 * Forwarding never delays the main loop: see licp_mqtt.h. A frame that cannot
 * be published is still in the frame store; it is only counted as lost here.
 *
 * @ingroup net
 */
#ifndef LICP_APP_MQTT_PUB_H
#define LICP_APP_MQTT_PUB_H

#include <stddef.h>
#include <stdint.h>

#include "licp/app/licp_config.h"
#include "licp/core/licp_pipeline.h"
#include "licp/net/licp_mqtt.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @addtogroup net
 *  @{ */

#define LICP_MQTT_PUB_KEEPALIVE_S 30u    /**< MQTT keepalive. */
#define LICP_MQTT_PUB_STATS_MS    30000u /**< Interval of gateway statistics messages. */
#define LICP_MQTT_PUB_TOPIC_LEN   96u    /**< Longest topic, including the NUL. */
#define LICP_MQTT_PUB_JSON_LEN    1024u  /**< Largest message (a 255-byte frame fits). */

/** @brief Publisher state. */
typedef struct {
    licp_mqtt_t mqtt;                                /**< MQTT client. */
    char        gateway_id[17];                      /**< Gateway EUI, 16 lower-case hex digits. */
    char        topic_up[LICP_MQTT_PUB_TOPIC_LEN];    /**< Uplink topic. */
    char        topic_stats[LICP_MQTT_PUB_TOPIC_LEN]; /**< Statistics topic. */
    uint64_t    now_ms;                              /**< Time of the last ::licp_mqtt_pub_poll. */
    uint64_t    next_stats_ms;                       /**< When the next statistics message is due. */
    uint32_t    uplink_id;                           /**< Last uplink ID sent (rxInfo.uplinkId). */
    uint32_t    rx_seen;                             /**< Frames seen by the hook since the last statistics message. */
    uint32_t    forwarded;                           /**< Uplinks queued on a live session. */
    uint32_t    lost;                                /**< Accepted chirp frames that could not be published. */
    uint32_t    skipped;                             /**< Accepted frames without chirp details (not forwarded). */
    uint32_t    lost_logged;                         /**< Value of @ref lost when last reported in the log. */
} licp_mqtt_pub_t;

/**
 * @brief Prepare the publisher from the configuration (mqtt_host, mqtt_port,
 *        mqtt_topic_prefix, gateway_id). No connection is made until ::licp_mqtt_pub_poll.
 * @param p   Publisher.
 * @param cfg Validated configuration with @c mqtt_host set.
 * @return ::LICP_OK or ::LICP_ERR_PARAM.
 */
licp_status_t licp_mqtt_pub_init(licp_mqtt_pub_t *p, const licp_config_t *cfg);

/**
 * @brief Pipeline hook (::licp_pipeline_hook_fn): publish accepted chirp frames.
 *        Register it with `licp_pipeline_add_hook(pipeline, licp_mqtt_pub_hook, p)`.
 * @param outcome Result of the frame checks.
 * @param f       Parsed frame (unused).
 * @param d       Device (unused).
 * @param rx      Reception record.
 * @param user    The ::licp_mqtt_pub_t.
 */
void licp_mqtt_pub_hook(licp_rx_outcome_t outcome, const licp_frame_t *f, const licp_device_t *d,
                        const licp_rx_frame_t *rx, void *user);

/**
 * @brief Run the MQTT client and send statistics when due. Never blocks; call it
 *        every main-loop pass.
 * @param p      Publisher.
 * @param now_ms Monotonic time in milliseconds.
 */
void licp_mqtt_pub_poll(licp_mqtt_pub_t *p, uint64_t now_ms);

/** @brief Disconnect from the broker. */
void licp_mqtt_pub_close(licp_mqtt_pub_t *p);

/**
 * @brief Format ChirpStack's JSON uplink message for one frame.
 * @param rx         Reception record (chirp details required).
 * @param gateway_id Gateway EUI, 16 hex digits.
 * @param uplink_id  Value for rxInfo.uplinkId.
 * @param out        Output buffer.
 * @param cap        Size of @p out.
 * @return Length written (excluding the NUL), or 0 if @p rx has no
 *         spreading factor, an argument is NULL or @p out is too small.
 */
size_t licp_mqtt_pub_format_uplink(const licp_rx_frame_t *rx, const char *gateway_id, uint32_t uplink_id,
                                   char *out, size_t cap);

/**
 * @brief Format ChirpStack's JSON gateway statistics message.
 * @param gateway_id Gateway EUI, 16 hex digits.
 * @param rx_frames  Frames received since the previous message (all with a good CRC).
 * @param out        Output buffer.
 * @param cap        Size of @p out.
 * @return Length written (excluding the NUL), or 0 if @p out is too small.
 */
size_t licp_mqtt_pub_format_stats(const char *gateway_id, uint32_t rx_frames, char *out, size_t cap);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* LICP_APP_MQTT_PUB_H */
