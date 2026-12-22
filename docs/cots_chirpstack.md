# COTS node to ChirpStack: design notes {#cots_chirpstack}

These notes cover the LICPD changes for the bench test in which a COTS LoRaWAN
node (IN865, OTAA, SF7 with ADR) sends uplinks through the SX1302 card on the
ZSOM-F01 to LICPD, and LICPD forwards each accepted frame to a stock ChirpStack
v4 over MQTT. LICPD acts as a receive-only gateway: the node joins once through
`lora_pkt_fwd`, and its session keys are copied into LICPD's configuration.

Each section matches one task in the team task sheet.

## T18: receive-only mode (`tx_backend = none`)

**Problem.** `app/main.c` handed the SX1302 back-end to the service as the
transmitter whenever either back-end was `sx1302`, so LICPD sent a beacon every
superframe even when only reception was wanted. With no transmitter at all,
`plan_window()` logged "transmission refused" for each planned transmission,
every 45.5 s.

**Change.**

- `tx_backend` accepts a third value, `none`. `licp_config_validate()` now
  rejects unknown back-end names (`rx_backend`: `sim`, `fhss`, `sx1302`;
  `tx_backend`: `sim`, `sx1302`, `none`), so a typo fails at start-up instead of
  silently leaving LICPD without a radio.
- `app/main.c` calls `licp_service_set_tx()` only when `tx_backend` names that
  back-end. The SX1302 back-end is still opened when `rx_backend = sx1302`.
- `plan_window()` still runs with no transmitter, so the beacon state (load
  period, acknowledgement map, emergency acknowledgements) advances exactly as
  in flight; it returns before the transmit loop and logs one debug line.

**Not changed.** The SX1302 driver still configures radio 0 as TX-capable; with
no transmit calls this has no effect on the air.

**Tests.** `Config.BackEndNamesAreChecked`,
`Service.ReceiveOnlyAcceptsFramesAndTransmitsNothing`.

## T19: bench settings and the IN865 channel list

### New settings

| Key | Example | Meaning |
|---|---|---|
| `channels_hz` | `865062500,865402500,865985000` | Explicit channel centres; sets `channel_count`. Empty = evenly spaced plan |
| `sx1302_radio0_hz`, `sx1302_radio1_hz` | `865300000`, `866385000` | SX1302 front-end centres; 0 = automatic |
| `test_device` | `01cfac9e:<32 hex digits>` | DevAddr (as ChirpStack shows it) and NwkSKey of the bench node |
| `gateway_id` | `0016c001f10f697c` | Gateway EUI registered in ChirpStack (stored lower case) |
| `mqtt_host`, `mqtt_port` | `192.168.10.3`, `1883` | MQTT broker; empty host = forwarding off (used by T16) |
| `mqtt_topic_prefix` | `in865` | ChirpStack region ID, first part of the topic |

The configuration file now also accepts inline comments: text from a `#`
that follows white space is ignored, so `tx_backend = none  # receive only`
works. A `#` with no space before it stays part of the value.

`licp_config_validate()` requires `gateway_id`, a non-zero port and a prefix
whenever `mqtt_host` is set.

### Channel list

**Problem.** The radio plan only knew evenly spaced channels
(first + n × spacing). The IN865 default channels are 865.0625, 865.4025 and
865.985 MHz: with 865.0625 MHz and 340 kHz spacing the third channel would be
865.7425 MHz, so frames on 865.985 MHz (about one in three) were lost or
dropped as `bad-format`.

**Change.** ::licp_region_t gains an optional list (`channel_list_hz`,
`channel_list_len`). When the list is set, ::licp_region_channel_hz reads it,
so every user of the plan (frame checks, store, SX1302 driver) sees the same
channels. ::licp_region_validate requires the list length to equal
`channel_count` and skips the spacing check. Emergency channels must be set
to none (`sos_channels =`) or to indices inside the list.

### SX1302 front-ends

**Problem.** `sx_start()` centred radio 0 on channels 0–3 and radio 1 on
channels 4–7 and fed channel *i* from radio *i*/4. With 3 channels it read
channel frequencies that do not exist (0 Hz), and even with 8 evenly spaced
channels it did not match the working packet-forwarder setup.

**Change.** The planning moved to a new module without libloragw,
licp_sx1302_plan.h, so it is unit-tested on the host:

- each front-end centre comes from `sx1302_radioN_hz`, or is automatic (the
  midpoint of channels 0–3 or 4–7, clamped to the channels that exist; this
  keeps the old layout for 8 evenly spaced channels);
- each channel is fed by the nearer front-end;
- a channel more than 737.5 kHz from both centres (libloragw's limit for a
  125 kHz channel) fails start-up with a message naming the channel, instead
  of an unexplained `lgw_start` failure.

With 865.3 and 866.385 MHz the result is radio 0 at IF −237.5 and
+102.5 kHz and radio 1 at −400 kHz, the same as the working
`global_conf_zsom_in865.json`. The driver logs each channel's radio and IF at
start-up.

### Test device and its frame counter

**Problem.** ::licp_device_table_upsert keeps the higher of the stored and
new frame counters, and the device table is reloaded from `devices.bin` at
start. After an OTAA rejoin that keeps the same DevAddr, the node counts from
0 again while LICPD still expects the old counter: the counter is rebuilt
wrongly and every frame fails as `bad-mic`.

**Change.** At start-up, after loading the device table, the service removes
the `test_device` entry and inserts it again with no counter
(`fcnt_valid = false`), bitmap bit 1 and priority class 1. The first frame then
sets the counter. A rejoin needs the new DevAddr and NwkSKey in the
configuration and a restart, as before.

**Tests.** `Region.ExplicitChannelListReplacesSpacing`, `Sx1302Plan.*` (4),
`Config.BenchKeysParse`, `Config.MqttNeedsGatewayId`,
`Config.InlineCommentsAreIgnored`, `Service.TestDeviceStartsWithFreshCounter`.

## T17: each frame's real spreading factor

**Problem.** The SX1302 driver set every frame's data rate to the fixed value
`LICP_DR_CHIRP` and dropped the spreading factor, bandwidth and coding rate
that libloragw reports. The bench node sends at SF7 with ADR on, so its SF can
change; ChirpStack needs the real values to show the frame and run ADR.

**Change.**

- ::licp_rx_frame_t gains `sf`, `bw_hz`, `cr`, `rf_chain`, `if_chain` and
  `count_us`. Back-ends that do not know them (simulation, frequency-hopping
  receiver) leave them 0.
- `sx_receive()` fills them from the libloragw packet (`datarate`,
  `bandwidth`, `coderate`, `rf_chain`, `if_chain`, `count_us`). `count_us`
  is kept for timed replies in the downlink work (T104).
- `datarate` stays `LICP_DR_CHIRP`, so the frame store's record format and the
  on-board computer protocol do not change.
- The service logs one line per processed frame:
  `rx 865062500 Hz SF7 BW125 RSSI -50.0 SNR 13.0 len 17 dev 01cfac9e fcnt 12: accepted`.
  Chirp frames (SF known) are logged at info level as test evidence; other
  frames at debug level, so a pass of frequency-hopping uplinks does not flood
  the log. Collision events are not logged.

**Tests.** `Service.ChirpFrameIsLoggedWithItsSpreadingFactor`. The libloragw
code conversion runs only on the board (part of T21).

## T16: forwarding to ChirpStack with a built-in MQTT client

T16 replaces T14 (cross-compiling libmosquitto): a small client written for
LICPD needs no extra library on the board and no cross-build, and it is
written to the main loop's rules.

### Modules

| Module | Role |
|---|---|
| licp_mqtt.h (`src/net`) | MQTT 3.1.1 client: CONNECT, PUBLISH at QoS 0, PINGREQ, DISCONNECT. No subscriptions |
| licp_mqtt_pub.h (`src/app`) | Pipeline hook that turns accepted frames into ChirpStack JSON uplinks; gateway statistics |
| licp_base64.h (`src/common`) | Base64 for the frame bytes and the reception context |

`app/main.c` creates the publisher when `mqtt_host` is set, registers its
hook on the service pipeline, and calls `licp_mqtt_pub_poll()` once per main-loop
pass (every 10 ms) with a monotonic clock, so setting the board's date does not
upset MQTT timing.

### Never blocking the main loop

- Non-blocking socket; `connect()` runs in the background and is checked with
  a zero-timeout `poll()`. `send()` and `recv()` use `MSG_DONTWAIT`; nothing
  waits.
- The broker must be a numeric address (`licp_config_validate()` checks it),
  because a name lookup can block.
- TCP connect plus CONNACK must finish within 5 s; a failed or lost connection
  is retried every 5 s. The first failure is logged as a warning, repeats only
  at debug level.
- Keepalive 30 s: a PINGREQ after 15 s without traffic; no PINGRESP within
  30 s ends the session.
- Bytes the socket does not take at once wait in an 8 KB send buffer (about
  20 uplinks). A publish with no session or no room is dropped and counted as
  lost. The frame itself is already in the frame store, so nothing is lost
  on board; when the session is back, the count is logged.

### Messages

Topic `<mqtt_topic_prefix>/gateway/<gateway_id>/event/up`, one message per
accepted frame with chirp details (from the SX1302 back-end), in the JSON form
of ChirpStack's `gw.UplinkFrame`:

```json
{"phyPayload":"<base64 frame>",
 "txInfo":{"frequency":865062500,"modulation":{"lora":{"bandwidth":125000,"spreadingFactor":7,"codeRate":"CR_4_5"}}},
 "rxInfo":{"gatewayId":"0016c001f10f697c","uplinkId":12,"rssi":-50,"snr":13.2,
           "channel":0,"rfChain":0,"context":"<base64 count_us>","crcStatus":"CRC_OK"}}
```

- No `time` field: the board clock may be wrong on the bench, and ChirpStack
  then uses its own receive time.
- `context` carries the concentrator counter, as a packet forwarder does, for
  timed downlinks later.
- Rejected frames (bad MIC, unknown device, duplicates) are not forwarded:
  LICPD's checks come first, as in flight.

Topic `.../event/stats` every 30 s (first one as soon as the session is up),
so ChirpStack shows the gateway as online:
`{"gatewayId":"…","rxPacketsReceived":N,"rxPacketsReceivedOk":N,"txPacketsReceived":0,"txPacketsEmitted":0}`.

### Checked against the bench ChirpStack (v4.20.2, laptop)

- Host `licpd` with `mqtt_host = 127.0.0.1`: connected, statistics message
  accepted (`json=true`, "Gateway partially updated").
- An uplink in exactly this format from an unregistered DevAddr was decoded
  ("Uplink received f_type=UnconfirmedDataUp") and then rejected for having
  no device session, as expected.

**Tests.** `Base64.*`, `Mqtt.*` (4, against a stub broker on 127.0.0.1),
`MqttPub.*` (2), and the numeric-address check in `Config.MqttNeedsGatewayId`.

## T20: bench configuration and start script

Both live in `tools/cots-chirpstack/`:

| File | Purpose |
|---|---|
| `licp-bench.conf` | SX1302 receive only on `/dev/spidev1.0`, the 3 IN865 channels, radio centres 865.3 / 866.385 MHz, no SOS channels, `test_device` placeholder, gateway `0016c001f10f697c`, MQTT to the laptop (192.168.10.3:1883, `in865`), storage in `/var/lib/licp-bench`, no on-board computer port |
| `start_licpd.sh` | Board-side start: clock, stop `lora_pkt_fwd`, device links, card reset, LICPD with a log file |

`start_licpd.sh [epoch_seconds]`, run from the directory holding `licpd`,
`licp-bench.conf` and the board's `reset_lgw.sh`:

1. Refuses to start while `test_device` still holds the placeholder, or if
   `licpd` is already running.
2. Sets the board clock from the argument (the board has no RTC time on the
   bench).
3. Stops `lora_pkt_fwd`, which holds the SX1302 SPI.
4. Links `/dev/i2c-10` to `/dev/i2c-1` (libloragw's temperature sensor) and
   checks that the `sx1302_spi` device exists.
5. `reset_lgw.sh stop` then `start`; on exit (Ctrl-C or error) the card is
   put back in reset with `reset_lgw.sh stop`.
6. Creates `/var/lib/licp-bench` and runs
   `licpd -c licp-bench.conf $LICPD_ARGS`, showing the log and saving it as
   `licpd-<date>-<time>.log`.

`LICP_CONF`, `LICPD`, `RESET_LGW` and `LICPD_ARGS` override the defaults
(for example `LICPD_ARGS=-v` for debug logging).

### Running the end-to-end test (T21)

On the laptop, from the repository:

```sh
./build.sh zsom --prefix aarch64-none-linux-gnu- --hal <sx1302_hal>
cp build-zsom/licpd licpd-board && aarch64-none-linux-gnu-strip licpd-board
scp -O licpd-board zsom:/home/root/css_j16_test/licpd
scp -O tools/cots-chirpstack/start_licpd.sh tools/cots-chirpstack/licp-bench.conf zsom:/home/root/css_j16_test/
```

Then:

1. Copy DevAddr and NwkSKey from ChirpStack (device st-node-1, Activation)
   into `test_device` in the board's `licp-bench.conf`.
2. Watch the broker: `docker exec -it chirpstack-docker-mosquitto-1 mosquitto_sub -t 'in865/gateway/#' -v`.
3. Start: `ssh -t zsom "cd /home/root/css_j16_test && ./start_licpd.sh $(date +%s)"`.
4. Expected log at start: one `sx1302` line per channel (radio 0 IF −237500
   and +102500 Hz, radio 1 IF −400000 Hz), `test device … installed`,
   `transmit off`, `connected to 192.168.10.3:1883`.
5. Per uplink: `rx 86xxxxxxx Hz SF7 BW125 … dev <DevAddr> fcnt N: accepted`, one
   message on `…/event/up`, and the frame in ChirpStack's device page.

### T21 result (22 Dec 2026): passed

- **Binary:** the stripped build of 63ac8fe (md5 `12ba38e64e1b8265d020225dd156a773`).
- **Node:** joined again by OTAA through `lora_pkt_fwd`; new DevAddr `006364e6`.
- **Right key:**
  - fcnt 228–233 were `accepted` on all three channels (radio 0 and radio 1).
  - SF10 and SF11 were reported correctly.
  - Each frame gave one `event/up`, and ChirpStack showed the uplinks.
  - Stats were accepted with `txPacketsEmitted` 0.
- **Wrong key:** fcnt 285–286 were rejected as `bad-mic`, and nothing was forwarded.
- **ADR:** ChirpStack's `command/down` replies were not transmitted, so the node's ADR raised its SF from SF7 to SF12.
- **Card sensor:** the card's temperature sensor (i2c 0x48) stopped answering after `lora_pkt_fwd` was stopped with Ctrl-C. A full power-off fixed it. While the sensor was missing, `lgw_receive()` failed on every 10 ms poll and the HAL printed an error each time.

The full test notes are in smiot-workflows, `licp/tests/cots-chirpstack`.

## Next steps

1. **T23:** 48 s superframe (4 s beacon window + 11 slots × 4 s), to match licp/fw.
2. **T105:** transmit ChirpStack downlinks (`command/down`), so ADR works.
3. **Missing temperature sensor:** after repeated `lgw_receive()` failures, LICPD should:
   - log one rate-limited warning
   - back off
   - reset the card
   - exit if the card stays down
