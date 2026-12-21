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
