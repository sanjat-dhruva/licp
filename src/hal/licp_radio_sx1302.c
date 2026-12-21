/**
 * @file licp_radio_sx1302.c
 * @brief SX1302 back-end implementation over Semtech libloragw.
 *
 * Compiled only when LICP_WITH_LIBLORAGW is enabled (see CMakeLists.txt).
 *
 * @ingroup hal
 */
#include "licp/hal/licp_radio_sx1302.h"

#include <string.h>

#include "licp/common/licp_log.h"
#include "licp/hal/licp_sx1302_plan.h"
#include "loragw_hal.h"

/** Module tag used in log messages. */
static const char *TAG = "sx1302";

/** @brief libloragw data-rate code for a spreading factor. */
static uint32_t dr_of_sf(uint8_t sf)
{
    switch (sf) {
    case 7:  return DR_LORA_SF7;
    case 8:  return DR_LORA_SF8;
    case 9:  return DR_LORA_SF9;
    case 10: return DR_LORA_SF10;
    case 11: return DR_LORA_SF11;
    default: return DR_LORA_SF12;
    }
}

/** @brief libloragw bandwidth code for a bandwidth in hertz. */
static uint8_t bw_code(uint32_t hz)
{
    return (hz == 500000u) ? BW_500KHZ : (hz == 250000u) ? BW_250KHZ : BW_125KHZ;
}

/** @brief Spreading factor of a libloragw LoRa data-rate code (0 if not LoRa SF5..SF12). */
static uint8_t sf_of_dr(uint32_t dr)
{
    return (dr >= DR_LORA_SF5 && dr <= DR_LORA_SF12) ? (uint8_t)(5u + (dr - DR_LORA_SF5)) : 0u;
}

/** @brief Bandwidth in hertz of a libloragw bandwidth code (0 if unknown). */
static uint32_t hz_of_bw(uint8_t code)
{
    switch (code) {
    case BW_125KHZ: return 125000u;
    case BW_250KHZ: return 250000u;
    case BW_500KHZ: return 500000u;
    default:        return 0u;
    }
}

/** @brief Coding-rate index 1..4 (4/5..4/8) of a libloragw code (0 if unknown). */
static uint8_t cr_of_code(uint8_t code)
{
    return (code >= CR_LORA_4_5 && code <= CR_LORA_4_8) ? (uint8_t)(1u + (code - CR_LORA_4_5)) : 0u;
}

/** @brief Configure board, radio front-ends and receive channels, then start the concentrator. */
static licp_status_t sx_start(void *ctx)
{
    licp_radio_sx1302_t *sx = (licp_radio_sx1302_t *)ctx;
    struct lgw_conf_board_s board;
    memset(&board, 0, sizeof(board));
    board.lorawan_public = true;
    board.clksrc = 0;
    board.full_duplex = false;
    board.com_type = LGW_COM_SPI;
    size_t plen = strlen(sx->spi_path);
    if (plen >= sizeof(board.com_path)) {
        return LICP_ERR_PARAM;
    }
    memcpy(board.com_path, sx->spi_path, plen + 1u);
    if (lgw_board_setconf(&board) != LGW_HAL_SUCCESS) {
        return LICP_ERR_IO;
    }

    /* Radio front-ends and the channel each one feeds. TX uses radio 0. */
    licp_sx1302_plan_t plan;
    if (licp_sx1302_plan(sx->region, sx->radio_hz, &plan) != LICP_OK) {
        LICP_LOGE(TAG, "channel %u (%u Hz) is out of reach of both radios (%u and %u Hz): set sx1302_radio0_hz / "
                       "sx1302_radio1_hz",
                  (unsigned)plan.channel_count, (unsigned)licp_region_channel_hz(sx->region, plan.channel_count),
                  (unsigned)plan.centre_hz[0], (unsigned)plan.centre_hz[1]);
        return LICP_ERR_PARAM;
    }
    for (uint8_t r = 0; r < LICP_SX1302_RADIOS; ++r) {
        struct lgw_conf_rxrf_s rf;
        memset(&rf, 0, sizeof(rf));
        rf.enable = true;
        rf.freq_hz = plan.centre_hz[r];
        rf.rssi_offset = -215.4f;
        rf.type = LGW_RADIO_TYPE_SX1250;
        rf.tx_enable = (r == 0u);
        if (lgw_rxrf_setconf(r, &rf) != LGW_HAL_SUCCESS) {
            return LICP_ERR_IO;
        }
    }
    for (uint8_t i = 0; i < plan.channel_count; ++i) {
        struct lgw_conf_rxif_s ifc;
        memset(&ifc, 0, sizeof(ifc));
        ifc.enable = true;
        ifc.rf_chain = plan.rf_chain[i];
        ifc.freq_hz = plan.if_hz[i];
        if (lgw_rxif_setconf(i, &ifc) != LGW_HAL_SUCCESS) {
            LICP_LOGE(TAG, "channel %u: IF %d Hz rejected by libloragw", (unsigned)i, (int)plan.if_hz[i]);
            return LICP_ERR_IO;
        }
        LICP_LOGI(TAG, "channel %u: %u Hz on radio %u (centre %u Hz, IF %+d Hz)", (unsigned)i,
                  (unsigned)licp_region_channel_hz(sx->region, i), (unsigned)plan.rf_chain[i],
                  (unsigned)plan.centre_hz[plan.rf_chain[i]], (int)plan.if_hz[i]);
    }
    if (lgw_start() != LGW_HAL_SUCCESS) {
        LICP_LOGE(TAG, "lgw_start failed on %s", sx->spi_path);
        return LICP_ERR_IO;
    }
    sx->started = 1;
    return LICP_OK;
}

/** @brief Fetch received chirp frames and convert their timestamps to navigation time. */
static size_t sx_receive(void *ctx, licp_rx_frame_t *out, size_t max)
{
    licp_radio_sx1302_t *sx = (licp_radio_sx1302_t *)ctx;
    if (!sx->started || max == 0u) {
        return 0;
    }
    struct lgw_pkt_rx_s pkts[16];
    uint8_t want = (uint8_t)((max < 16u) ? max : 16u);
    int n = lgw_receive(want, pkts);
    if (n <= 0) {
        if (n < 0) {
            sx->st.rx_errors++;
        }
        return 0;
    }
    uint32_t cnt_now = 0;
    (void)lgw_get_instcnt(&cnt_now);
    uint64_t now_ms = licp_clock_now(sx->clock);
    size_t k = 0;
    for (int i = 0; i < n; ++i) {
        const struct lgw_pkt_rx_s *p = &pkts[i];
        if (p->status != STAT_CRC_OK || p->size > LICP_FRAME_MAX_LEN) {
            sx->st.rx_errors++;
            continue;
        }
        licp_rx_frame_t *f = &out[k++];
        memset(f, 0, sizeof(*f));
        memcpy(f->phy, p->payload, p->size);
        f->len = p->size;
        uint32_t age_us = cnt_now - p->count_us; /* wraps correctly in 32 bits */
        f->gnss_ms = now_ms - age_us / 1000u;
        f->freq_hz = p->freq_hz;
        f->datarate = LICP_DR_CHIRP; /* the store keeps the uplink class; SF and the rest travel below */
        f->rssi_x10 = (int16_t)(p->rssic * 10.0f);
        f->snr_x10 = (int16_t)(p->snr * 10.0f);
        if (p->modulation == MOD_LORA) {
            f->sf = sf_of_dr(p->datarate);
            f->bw_hz = hz_of_bw(p->bandwidth);
            f->cr = cr_of_code(p->coderate);
        }
        f->rf_chain = p->rf_chain;
        f->if_chain = p->if_chain;
        f->count_us = p->count_us;
        sx->st.rx_frames++;
    }
    return k;
}

/** @brief Queue a timed transmission, converting navigation time to the concentrator counter. */
static licp_status_t sx_transmit(void *ctx, const licp_tx_request_t *req)
{
    licp_radio_sx1302_t *sx = (licp_radio_sx1302_t *)ctx;
    if (!sx->started) {
        return LICP_ERR_STATE;
    }
    uint32_t cnt_now = 0;
    (void)lgw_get_instcnt(&cnt_now);
    uint64_t now_ms = licp_clock_now(sx->clock);
    if (req->time_ms <= now_ms + 5u) {
        sx->st.tx_rejected++;
        return LICP_ERR_TIMEOUT; /* too late */
    }
    struct lgw_pkt_tx_s pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.freq_hz = req->freq_hz;
    pkt.tx_mode = TIMESTAMPED;
    pkt.count_us = cnt_now + (uint32_t)((req->time_ms - now_ms) * 1000u);
    pkt.rf_chain = 0;
    pkt.rf_power = req->power_dbm;
    pkt.modulation = MOD_LORA;
    pkt.bandwidth = bw_code(req->mod.bw_hz);
    pkt.datarate = dr_of_sf(req->mod.sf);
    pkt.coderate = (uint8_t)(CR_LORA_4_5 + (req->mod.cr - 1u));
    pkt.invert_pol = true; /* downlinks use inverted polarity */
    pkt.preamble = req->mod.preamble_syms;
    pkt.no_crc = !req->mod.crc_on;
    pkt.no_header = !req->mod.explicit_header;
    pkt.size = (uint16_t)req->len;
    memcpy(pkt.payload, req->payload, req->len);
    if (lgw_send(&pkt) != LGW_HAL_SUCCESS) {
        sx->st.tx_rejected++;
        return LICP_ERR_IO;
    }
    sx->st.tx_ok++;
    return LICP_OK;
}

/** @brief Copy statistics. */
static void sx_stats(void *ctx, licp_radio_stats_t *st)
{
    *st = ((licp_radio_sx1302_t *)ctx)->st;
}

/** @brief Stop the concentrator. */
static void sx_stop(void *ctx)
{
    licp_radio_sx1302_t *sx = (licp_radio_sx1302_t *)ctx;
    if (sx->started) {
        (void)lgw_stop();
        sx->started = 0;
    }
}

const licp_radio_ops_t licp_radio_sx1302_ops = {"sx1302", sx_start, sx_receive, sx_transmit, sx_stats, sx_stop};

licp_status_t licp_radio_sx1302_init(licp_radio_sx1302_t *sx, const char *spi_path, const licp_region_t *region,
                                     const licp_clock_t *clock, licp_radio_t *radio)
{
    if (sx == NULL || spi_path == NULL || region == NULL || clock == NULL || radio == NULL ||
        strlen(spi_path) >= sizeof(sx->spi_path)) {
        return LICP_ERR_PARAM;
    }
    memset(sx, 0, sizeof(*sx));
    memcpy(sx->spi_path, spi_path, strlen(spi_path) + 1u);
    sx->region = region;
    sx->clock = clock;
    radio->ops = &licp_radio_sx1302_ops;
    radio->ctx = sx;
    return LICP_OK;
}

void licp_radio_sx1302_set_radio_hz(licp_radio_sx1302_t *sx, uint32_t radio0_hz, uint32_t radio1_hz)
{
    if (sx != NULL) {
        sx->radio_hz[0] = radio0_hz;
        sx->radio_hz[1] = radio1_hz;
    }
}
