/**
 * @file test_mqtt.cpp
 * @brief Base64, the MQTT 3.1.1 client against a local stub broker, and the
 *        ChirpStack uplink publisher.
 */
#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <string>
#include <vector>

#include "test_util.hpp"

extern "C" {
#include "licp/app/licp_config.h"
#include "licp/app/licp_mqtt_pub.h"
#include "licp/common/licp_base64.h"
#include "licp/common/licp_log.h"
#include "licp/net/licp_mqtt.h"
}

/* ------------------------------- Base64 ---------------------------------- */

TEST(Base64, Rfc4648Vectors)
{
    const char *in[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    const char *want[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; ++i) {
        char out[16];
        size_t n = licp_base64_encode(reinterpret_cast<const uint8_t *>(in[i]), std::strlen(in[i]), out, sizeof(out));
        EXPECT_EQ(n, std::strlen(want[i]));
        EXPECT_STREQ(out, want[i]);
    }
    char small[8];
    EXPECT_EQ(licp_base64_encode(reinterpret_cast<const uint8_t *>("foobar"), 6, small, sizeof(small)), 0u);
    EXPECT_STREQ(small, "");
}

/* ---------------------------- Stub broker -------------------------------- */

namespace {

/** A TCP listener on 127.0.0.1 that accepts one client at a time and reads raw bytes. */
class StubBroker {
public:
    StubBroker()
    {
        lfd = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        bind(lfd, reinterpret_cast<sockaddr *>(&a), sizeof(a));
        listen(lfd, 4);
        socklen_t sl = sizeof(a);
        getsockname(lfd, reinterpret_cast<sockaddr *>(&a), &sl);
        port = ntohs(a.sin_port);
    }
    ~StubBroker()
    {
        drop();
        if (lfd >= 0) {
            close(lfd);
        }
    }
    /** Accept the pending connection (waits up to 1 s). */
    bool accept_client()
    {
        pollfd p{lfd, POLLIN, 0};
        if (poll(&p, 1, 1000) != 1) {
            return false;
        }
        cfd = accept(lfd, nullptr, nullptr);
        return cfd >= 0;
    }
    /** Read exactly @p n bytes (waits up to 1 s). */
    std::vector<uint8_t> read_n(size_t n)
    {
        std::vector<uint8_t> v;
        while (v.size() < n) {
            pollfd p{cfd, POLLIN, 0};
            if (poll(&p, 1, 1000) != 1) {
                break;
            }
            uint8_t b[4096];
            ssize_t r = recv(cfd, b, std::min(sizeof(b), n - v.size()), 0);
            if (r <= 0) {
                break;
            }
            v.insert(v.end(), b, b + r);
        }
        return v;
    }
    /** Read one MQTT packet (type, remaining length, body). */
    std::vector<uint8_t> read_packet()
    {
        std::vector<uint8_t> pkt = read_n(1);
        if (pkt.empty()) {
            return pkt;
        }
        size_t len = 0, mult = 1;
        for (int i = 0; i < 4; ++i) {
            auto b = read_n(1);
            if (b.empty()) {
                return {};
            }
            pkt.push_back(b[0]);
            len += (b[0] & 0x7Fu) * mult;
            mult *= 128u;
            if ((b[0] & 0x80u) == 0u) {
                break;
            }
        }
        auto body = read_n(len);
        pkt.insert(pkt.end(), body.begin(), body.end());
        return pkt;
    }
    /** True if a connection is waiting to be accepted within @p ms. */
    bool pending(int ms)
    {
        pollfd p{lfd, POLLIN, 0};
        return poll(&p, 1, ms) == 1;
    }
    /** True if nothing arrives within @p ms. */
    bool silent(int ms)
    {
        pollfd p{cfd, POLLIN, 0};
        return poll(&p, 1, ms) == 0;
    }
    void send_bytes(std::vector<uint8_t> b) { send(cfd, b.data(), b.size(), MSG_NOSIGNAL); }
    void drop()
    {
        if (cfd >= 0) {
            close(cfd);
            cfd = -1;
        }
    }
    void stop_listening()
    {
        close(lfd);
        lfd = -1;
    }

    int lfd = -1;
    int cfd = -1;
    uint16_t port = 0;
};

/** Topic and payload of a QoS 0 PUBLISH packet read by ::StubBroker::read_packet. */
bool split_publish(const std::vector<uint8_t> &pkt, std::string *topic, std::string *payload)
{
    if (pkt.size() < 4 || pkt[0] != 0x30) {
        return false;
    }
    size_t i = 1;
    while (pkt[i] & 0x80u) {
        ++i;
    }
    ++i;
    size_t tl = (size_t(pkt[i]) << 8) | pkt[i + 1];
    *topic = std::string(pkt.begin() + long(i + 2), pkt.begin() + long(i + 2 + tl));
    *payload = std::string(pkt.begin() + long(i + 2 + tl), pkt.end());
    return true;
}

/** Poll the client a few times at time @p now so a loopback exchange completes. */
void spin(licp_mqtt_t *m, uint64_t now)
{
    for (int i = 0; i < 20; ++i) {
        licp_mqtt_poll(m, now);
        usleep(1000);
    }
}

} // namespace

/* ------------------------------ MQTT client ------------------------------ */

TEST(Mqtt, InitRejectsBadArguments)
{
    licp_mqtt_t m;
    EXPECT_EQ(licp_mqtt_init(&m, "", 1883, "id", 30), LICP_ERR_PARAM);
    EXPECT_EQ(licp_mqtt_init(&m, "127.0.0.1", 0, "id", 30), LICP_ERR_PARAM);
    EXPECT_EQ(licp_mqtt_init(&m, "127.0.0.1", 1883, "", 30), LICP_ERR_PARAM);
    EXPECT_EQ(licp_mqtt_init(&m, "127.0.0.1", 1883, "a-client-id-longer-than-23", 30), LICP_ERR_PARAM);
    EXPECT_EQ(licp_mqtt_init(&m, "127.0.0.1", 1883, "id", 0), LICP_ERR_PARAM);
}

TEST(Mqtt, ConnectPublishKeepaliveAndReconnect)
{
    licp_log_set_level(LICP_LOG_ERROR);
    StubBroker b;
    licp_mqtt_t m;
    ASSERT_EQ(licp_mqtt_init(&m, "127.0.0.1", b.port, "licpd-test", 10), LICP_OK);
    EXPECT_FALSE(licp_mqtt_is_up(&m));

    /* Publishing before a session exists is counted as lost, not queued. */
    EXPECT_EQ(licp_mqtt_publish(&m, "t", reinterpret_cast<const uint8_t *>("x"), 1, 0), LICP_ERR_STATE);

    /* CONNECT: MQTT 3.1.1, clean session, keepalive 10 s, client id. */
    spin(&m, 0);
    ASSERT_TRUE(b.accept_client());
    spin(&m, 0);
    auto c = b.read_packet();
    const std::vector<uint8_t> want = {0x10, 22, 0, 4, 'M', 'Q', 'T', 'T', 4, 0x02, 0, 10, 0, 10,
                                       'l',  'i', 'c', 'p', 'd', '-', 't', 'e', 's', 't'};
    EXPECT_EQ(c, want);
    EXPECT_FALSE(licp_mqtt_is_up(&m));

    /* CONNACK accepted. */
    b.send_bytes({0x20, 0x02, 0x00, 0x00});
    spin(&m, 100);
    ASSERT_TRUE(licp_mqtt_is_up(&m));

    /* PUBLISH QoS 0. */
    const std::string body = "{\"hello\":1}";
    ASSERT_EQ(licp_mqtt_publish(&m, "in865/gateway/0016c001f10f697c/event/up",
                                reinterpret_cast<const uint8_t *>(body.data()), body.size(), 200),
              LICP_OK);
    std::string topic, payload;
    ASSERT_TRUE(split_publish(b.read_packet(), &topic, &payload));
    EXPECT_EQ(topic, "in865/gateway/0016c001f10f697c/event/up");
    EXPECT_EQ(payload, body);

    /* Keepalive: PINGREQ after half the interval without traffic. */
    spin(&m, 4000);
    EXPECT_TRUE(b.silent(20));
    spin(&m, 5300);
    EXPECT_EQ(b.read_packet(), (std::vector<uint8_t>{0xC0, 0x00}));
    b.send_bytes({0xD0, 0x00});
    spin(&m, 5400);
    EXPECT_TRUE(licp_mqtt_is_up(&m));

    /* Broker closes: session down, publishes lost, reconnect only after 5 s. */
    b.drop();
    spin(&m, 6000);
    EXPECT_FALSE(licp_mqtt_is_up(&m));
    EXPECT_EQ(licp_mqtt_publish(&m, "t", nullptr, 0, 6000), LICP_ERR_STATE);
    spin(&m, 6000 + LICP_MQTT_RETRY_MS - 1);
    EXPECT_FALSE(b.pending(20)); /* no new connection before the retry time */
    spin(&m, 6000 + LICP_MQTT_RETRY_MS);
    ASSERT_TRUE(b.accept_client());
    spin(&m, 6000 + LICP_MQTT_RETRY_MS);
    EXPECT_EQ(b.read_packet().at(0), 0x10);
    b.send_bytes({0x20, 0x02, 0x00, 0x00});
    spin(&m, 6000 + LICP_MQTT_RETRY_MS + 10);
    EXPECT_TRUE(licp_mqtt_is_up(&m));

    licp_mqtt_stats_t st;
    licp_mqtt_get_stats(&m, &st);
    EXPECT_EQ(st.connects, 2u);
    EXPECT_EQ(st.published, 1u);
    EXPECT_EQ(st.lost, 2u);
    EXPECT_GE(st.failures, 1u);

    /* Clean close sends DISCONNECT. */
    licp_mqtt_close(&m);
    EXPECT_EQ(b.read_packet(), (std::vector<uint8_t>{0xE0, 0x00}));
}

TEST(Mqtt, NoPingRespDropsTheSession)
{
    licp_log_set_level(LICP_LOG_ERROR);
    StubBroker b;
    licp_mqtt_t m;
    ASSERT_EQ(licp_mqtt_init(&m, "127.0.0.1", b.port, "licpd-test", 2), LICP_OK);
    spin(&m, 0);
    ASSERT_TRUE(b.accept_client());
    spin(&m, 0);
    b.read_packet();
    b.send_bytes({0x20, 0x02, 0x00, 0x00});
    spin(&m, 10);
    ASSERT_TRUE(licp_mqtt_is_up(&m));
    spin(&m, 1100); /* PINGREQ sent */
    EXPECT_EQ(b.read_packet(), (std::vector<uint8_t>{0xC0, 0x00}));
    spin(&m, 3200); /* no PINGRESP within the keepalive */
    EXPECT_FALSE(licp_mqtt_is_up(&m));
    licp_mqtt_close(&m);
}

TEST(Mqtt, RefusedConnectionAndRejectedConnackAreRetried)
{
    licp_log_set_level(LICP_LOG_ERROR);
    StubBroker b;
    licp_mqtt_t m;
    ASSERT_EQ(licp_mqtt_init(&m, "127.0.0.1", b.port, "licpd-test", 30), LICP_OK);
    spin(&m, 0);
    ASSERT_TRUE(b.accept_client());
    spin(&m, 0);
    b.read_packet();
    b.send_bytes({0x20, 0x02, 0x00, 0x05}); /* not authorised */
    spin(&m, 10);
    EXPECT_FALSE(licp_mqtt_is_up(&m));

    b.drop();
    b.stop_listening(); /* now nothing listens on the port */
    spin(&m, 10 + LICP_MQTT_RETRY_MS);
    EXPECT_FALSE(licp_mqtt_is_up(&m));
    licp_mqtt_stats_t st;
    licp_mqtt_get_stats(&m, &st);
    EXPECT_EQ(st.connects, 0u);
    EXPECT_GE(st.failures, 2u);
    licp_mqtt_close(&m);
}

/* ------------------------- ChirpStack publisher -------------------------- */

namespace {
licp_rx_frame_t bench_frame()
{
    licp_rx_frame_t rx;
    std::memset(&rx, 0, sizeof(rx));
    const uint8_t phy[4] = {0x40, 0x9E, 0xAC, 0xCF};
    std::memcpy(rx.phy, phy, sizeof(phy));
    rx.len = sizeof(phy);
    rx.freq_hz = 865985000u;
    rx.sf = 7;
    rx.bw_hz = 125000;
    rx.cr = 1;
    rx.rssi_x10 = -505;
    rx.snr_x10 = -25;
    rx.rf_chain = 1;
    rx.if_chain = 2;
    rx.count_us = 0x01020304u;
    return rx;
}
} // namespace

TEST(MqttPub, UplinkJsonMatchesChirpStackFormat)
{
    licp_rx_frame_t rx = bench_frame();
    char out[LICP_MQTT_PUB_JSON_LEN];
    size_t n = licp_mqtt_pub_format_uplink(&rx, "0016c001f10f697c", 12, out, sizeof(out));
    ASSERT_GT(n, 0u);
    EXPECT_STREQ(out,
                 "{\"phyPayload\":\"QJ6szw==\","
                 "\"txInfo\":{\"frequency\":865985000,\"modulation\":{\"lora\":{\"bandwidth\":125000,"
                 "\"spreadingFactor\":7,\"codeRate\":\"CR_4_5\"}}},"
                 "\"rxInfo\":{\"gatewayId\":\"0016c001f10f697c\",\"uplinkId\":12,\"rssi\":-51,\"snr\":-2.5,"
                 "\"channel\":2,\"rfChain\":1,\"context\":\"AQIDBA==\",\"crcStatus\":\"CRC_OK\"}}");
    EXPECT_EQ(n, std::strlen(out));

    rx.sf = 0; /* no chirp details: not a ChirpStack uplink */
    EXPECT_EQ(licp_mqtt_pub_format_uplink(&rx, "0016c001f10f697c", 1, out, sizeof(out)), 0u);
    rx.sf = 7;
    EXPECT_EQ(licp_mqtt_pub_format_uplink(&rx, "0016c001f10f697c", 1, out, 40), 0u);

    n = licp_mqtt_pub_format_stats("0016c001f10f697c", 3, out, sizeof(out));
    EXPECT_STREQ(out, "{\"gatewayId\":\"0016c001f10f697c\",\"rxPacketsReceived\":3,\"rxPacketsReceivedOk\":3,"
                      "\"txPacketsReceived\":0,\"txPacketsEmitted\":0}");
}

TEST(MqttPub, ForwardsOnlyAcceptedChirpFrames)
{
    licp_log_set_level(LICP_LOG_ERROR);
    StubBroker b;
    licp_config_t cfg;
    licp_config_default(&cfg);
    ASSERT_EQ(licp_config_set(&cfg, "mqtt_host", "127.0.0.1"), LICP_OK);
    ASSERT_EQ(licp_config_set(&cfg, "mqtt_port", std::to_string(b.port).c_str()), LICP_OK);
    ASSERT_EQ(licp_config_set(&cfg, "gateway_id", "0016C001F10F697C"), LICP_OK);
    ASSERT_EQ(licp_config_validate(&cfg), LICP_OK);

    static licp_mqtt_pub_t p;
    ASSERT_EQ(licp_mqtt_pub_init(&p, &cfg), LICP_OK);
    EXPECT_STREQ(p.topic_up, "in865/gateway/0016c001f10f697c/event/up");

    /* Frame accepted while the broker is not yet connected: counted lost. */
    licp_rx_frame_t rx = bench_frame();
    licp_mqtt_pub_hook(LICP_RX_ACCEPTED, nullptr, nullptr, &rx, &p);
    EXPECT_EQ(p.lost, 1u);

    for (int i = 0; i < 20; ++i) {
        licp_mqtt_pub_poll(&p, 0);
        usleep(1000);
    }
    ASSERT_TRUE(b.accept_client());
    for (int i = 0; i < 20; ++i) {
        licp_mqtt_pub_poll(&p, 0);
        usleep(1000);
    }
    EXPECT_EQ(b.read_packet().at(0), 0x10);
    b.send_bytes({0x20, 0x02, 0x00, 0x00});
    for (int i = 0; i < 20; ++i) {
        licp_mqtt_pub_poll(&p, 10);
        usleep(1000);
    }
    ASSERT_TRUE(licp_mqtt_is_up(&p.mqtt));

    /* First statistics message as soon as the session is up. */
    std::string topic, payload;
    ASSERT_TRUE(split_publish(b.read_packet(), &topic, &payload));
    EXPECT_EQ(topic, "in865/gateway/0016c001f10f697c/event/stats");
    EXPECT_NE(payload.find("\"rxPacketsReceived\":1"), std::string::npos) << payload;

    /* A rejected frame and a frame without chirp details are not forwarded. */
    licp_mqtt_pub_hook(LICP_RX_BAD_MIC, nullptr, nullptr, &rx, &p);
    licp_rx_frame_t fhss = rx;
    fhss.sf = 0;
    licp_mqtt_pub_hook(LICP_RX_ACCEPTED, nullptr, nullptr, &fhss, &p);
    EXPECT_EQ(p.skipped, 1u);
    EXPECT_TRUE(b.silent(20));

    /* An accepted chirp frame is forwarded with uplink ID 1. */
    licp_mqtt_pub_hook(LICP_RX_ACCEPTED, nullptr, nullptr, &rx, &p);
    ASSERT_TRUE(split_publish(b.read_packet(), &topic, &payload));
    EXPECT_EQ(topic, "in865/gateway/0016c001f10f697c/event/up");
    EXPECT_NE(payload.find("\"uplinkId\":1,"), std::string::npos) << payload;
    EXPECT_NE(payload.find("\"frequency\":865985000"), std::string::npos) << payload;
    EXPECT_EQ(p.forwarded, 1u);
    licp_mqtt_pub_close(&p);
}
