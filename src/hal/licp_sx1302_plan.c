/**
 * @file licp_sx1302_plan.c
 * @brief Channel-to-front-end planning for the SX1302 back-end.
 * @ingroup hal
 */
#include "licp/hal/licp_sx1302_plan.h"

#include <string.h>

/** @brief Signed offset of frequency @p f from @p centre, in hertz. */
static int64_t offset_hz(uint32_t f, uint32_t centre)
{
    return (int64_t)f - (int64_t)centre;
}

/** @brief Absolute value of a 64-bit offset. */
static int64_t abs64(int64_t x)
{
    return (x < 0) ? -x : x;
}

licp_status_t licp_sx1302_plan(const licp_region_t *region, const uint32_t *radio_hz,
                               licp_sx1302_plan_t *out)
{
    if (region == NULL || out == NULL || licp_region_validate(region) != LICP_OK) {
        return LICP_ERR_PARAM;
    }
    memset(out, 0, sizeof(*out));
    uint8_t n = (region->channel_count < LICP_SX1302_RX_CHANNELS) ? region->channel_count
                                                                  : (uint8_t)LICP_SX1302_RX_CHANNELS;

    for (uint8_t r = 0; r < LICP_SX1302_RADIOS; ++r) {
        if (radio_hz != NULL && radio_hz[r] != 0u) {
            out->centre_hz[r] = radio_hz[r];
            continue;
        }
        uint8_t first = (uint8_t)(r * 4u), last = (uint8_t)(r * 4u + 3u);
        if (first >= n) {
            first = (uint8_t)(n - 1u);
        }
        if (last >= n) {
            last = (uint8_t)(n - 1u);
        }
        uint32_t lo = licp_region_channel_hz(region, first);
        uint32_t hi = licp_region_channel_hz(region, last);
        out->centre_hz[r] = (uint32_t)(((uint64_t)lo + hi) / 2u);
    }

    for (uint8_t i = 0; i < n; ++i) {
        uint32_t f = licp_region_channel_hz(region, i);
        int64_t d0 = offset_hz(f, out->centre_hz[0]);
        int64_t d1 = offset_hz(f, out->centre_hz[1]);
        uint8_t rf = (abs64(d1) < abs64(d0)) ? 1u : 0u;
        int64_t d = (rf == 0u) ? d0 : d1;
        if (abs64(d) > LICP_SX1302_MAX_IF_HZ) {
            out->channel_count = i;
            return LICP_ERR_PARAM;
        }
        out->rf_chain[i] = rf;
        out->if_hz[i] = (int32_t)d;
    }
    out->channel_count = n;
    return LICP_OK;
}
