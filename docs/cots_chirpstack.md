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
