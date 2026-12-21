/**
 * @file licp_sx1302_plan.h
 * @brief Split the receive channels of a radio plan across the two SX1302
 *        radio front-ends.
 *
 * The SX1302 has two radio front-ends (SX1250), each tuned to one centre
 * frequency, and eight multi-spreading-factor demodulators. Each demodulator
 * listens on one channel at an offset (intermediate frequency, IF) from the
 * centre of the front-end that feeds it.
 *
 * This module decides, for each channel, which front-end feeds it and at which
 * IF. It has no libloragw dependency, so it is built and unit-tested on any
 * host; licp_radio_sx1302.c applies the result to the hardware.
 *
 * @ingroup hal
 */
#ifndef LICP_HAL_SX1302_PLAN_H
#define LICP_HAL_SX1302_PLAN_H

#include <stdint.h>

#include "licp/common/licp_status.h"
#include "licp/region/licp_region.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @addtogroup hal
 *  @{ */

#define LICP_SX1302_RADIOS       2u /**< Radio front-ends on the SX1302 card. */
#define LICP_SX1302_RX_CHANNELS  8u /**< Multi-spreading-factor demodulators. */

/**
 * @brief Largest IF offset accepted for a 125 kHz channel, in hertz.
 *
 * libloragw (lgw_rxif_setconf) requires |IF| + bandwidth / 2 to stay within
 * half the 1.6 MHz radio band: 800 000 − 62 500.
 */
#define LICP_SX1302_MAX_IF_HZ 737500

/** @brief Result of ::licp_sx1302_plan. */
typedef struct {
    uint32_t centre_hz[LICP_SX1302_RADIOS];        /**< Centre frequency of each front-end. */
    uint8_t  channel_count;                        /**< Demodulators used (channels planned). */
    uint8_t  rf_chain[LICP_SX1302_RX_CHANNELS];    /**< Front-end feeding each channel. */
    int32_t  if_hz[LICP_SX1302_RX_CHANNELS];       /**< IF offset of each channel from its front-end centre. */
} licp_sx1302_plan_t;

/**
 * @brief Plan the front-end centres and the channel-to-front-end mapping.
 *
 * Front-end centres come from @p radio_hz when non-zero. A zero entry is
 * replaced by the midpoint of channels 0..3 (front-end 0) or 4..7
 * (front-end 1), clamped to the channels that exist; this reproduces the
 * evenly spaced 8-channel layout.
 *
 * Each of the first ::LICP_SX1302_RX_CHANNELS channels is fed by the nearer
 * front-end (front-end 0 on a tie).
 *
 * @param region   Radio plan (channels 0 .. min(channel_count, 8) − 1 are planned).
 * @param radio_hz Requested centre of each of the ::LICP_SX1302_RADIOS front-ends, 0 = automatic.
 *                 May be NULL (both automatic).
 * @param[out] out Plan.
 * @return ::LICP_OK; ::LICP_ERR_PARAM if an argument is NULL, the region is
 *         invalid, or a channel lies more than ::LICP_SX1302_MAX_IF_HZ from
 *         both front-ends. On ::LICP_ERR_PARAM for a channel out of reach,
 *         @p out holds the plan up to that channel and @c out->channel_count
 *         is the index of the channel that failed.
 */
licp_status_t licp_sx1302_plan(const licp_region_t *region, const uint32_t *radio_hz,
                               licp_sx1302_plan_t *out);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* LICP_HAL_SX1302_PLAN_H */
