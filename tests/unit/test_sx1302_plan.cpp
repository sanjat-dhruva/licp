/**
 * @file test_sx1302_plan.cpp
 * @brief Splitting the radio plan across the two SX1302 front-ends.
 */
#include <gtest/gtest.h>

#include <cstring>

extern "C" {
#include "licp/hal/licp_sx1302_plan.h"
#include "licp/region/licp_region.h"
}

namespace {
/** The three IN865 LoRaWAN default channels, as on the ground bench. */
licp_region_t in865_region()
{
    licp_region_t r;
    licp_region_default(&r);
    const uint32_t hz[3] = {865062500u, 865402500u, 865985000u};
    std::memcpy(r.channel_list_hz, hz, sizeof(hz));
    r.channel_list_len = 3;
    r.channel_count = 3;
    r.sos_count = 0;
    return r;
}
} // namespace

TEST(Sx1302Plan, BenchCentresMatchTheWorkingPacketForwarderConfig)
{
    licp_region_t r = in865_region();
    const uint32_t centres[2] = {865300000u, 866385000u};
    licp_sx1302_plan_t p;
    ASSERT_EQ(licp_sx1302_plan(&r, centres, &p), LICP_OK);
    ASSERT_EQ(p.channel_count, 3u);
    /* Same radios and IFs as global_conf_zsom_in865.json. */
    EXPECT_EQ(p.rf_chain[0], 0u);
    EXPECT_EQ(p.if_hz[0], -237500);
    EXPECT_EQ(p.rf_chain[1], 0u);
    EXPECT_EQ(p.if_hz[1], 102500);
    EXPECT_EQ(p.rf_chain[2], 1u);
    EXPECT_EQ(p.if_hz[2], -400000);
}

TEST(Sx1302Plan, AutomaticCentresKeepTheEvenlySpacedLayout)
{
    licp_region_t r;
    licp_region_default(&r); /* 855.1 MHz + n x 200 kHz */
    licp_sx1302_plan_t p;
    ASSERT_EQ(licp_sx1302_plan(&r, nullptr, &p), LICP_OK);
    ASSERT_EQ(p.channel_count, 8u);
    EXPECT_EQ(p.centre_hz[0], 855400000u);
    EXPECT_EQ(p.centre_hz[1], 856200000u);
    for (uint8_t i = 0; i < 8; ++i) {
        EXPECT_EQ(p.rf_chain[i], i / 4u) << "channel " << int(i);
        EXPECT_EQ(p.if_hz[i], -300000 + 200000 * int(i % 4u)) << "channel " << int(i);
    }
}

TEST(Sx1302Plan, AutomaticCentresWithFewerThanFourChannels)
{
    licp_region_t r = in865_region();
    licp_sx1302_plan_t p;
    ASSERT_EQ(licp_sx1302_plan(&r, nullptr, &p), LICP_OK);
    ASSERT_EQ(p.channel_count, 3u);
    for (uint8_t i = 0; i < 3; ++i) {
        EXPECT_LE(std::abs(p.if_hz[i]), LICP_SX1302_MAX_IF_HZ);
    }
}

TEST(Sx1302Plan, ChannelOutOfReachIsReported)
{
    licp_region_t r = in865_region();
    const uint32_t centres[2] = {865000000u, 865100000u};
    licp_sx1302_plan_t p;
    EXPECT_EQ(licp_sx1302_plan(&r, centres, &p), LICP_ERR_PARAM);
    EXPECT_EQ(p.channel_count, 2u); /* 865.985 MHz is 885 kHz from the nearer radio */
    EXPECT_EQ(licp_sx1302_plan(nullptr, centres, &p), LICP_ERR_PARAM);
}
