#!/bin/sh
# start_licpd.sh: start LICPD on the ZSOM-F01 for the COTS node to ChirpStack
# bench test (task T21). See docs/cots_chirpstack.md, section T20.
#
# Run it on the board from the directory that holds licpd, licp-bench.conf and
# the board's reset_lgw.sh (/home/root/css_j16_test). From the laptop, passing
# the laptop's time so the board clock is right:
#
#   ssh -t zsom "cd /home/root/css_j16_test && ./start_licpd.sh $(date +%s)"
#
# Arguments: [epoch_seconds]  set the board clock first (optional)
# Environment: LICP_CONF (default ./licp-bench.conf), LICPD (default ./licpd),
#              RESET_LGW (default ./reset_lgw.sh), LICPD_ARGS (e.g. -v).
# Ctrl-C stops LICPD; the card is then put back in reset.

set -u
cd "$(dirname "$0")" || exit 1

CONF=${LICP_CONF:-./licp-bench.conf}
LICPD=${LICPD:-./licpd}
RESET=${RESET_LGW:-./reset_lgw.sh}
ARGS=${LICPD_ARGS:-}
DATA_DIR=/var/lib/licp-bench

die() {
    echo "start_licpd: $*" >&2
    exit 1
}

# ---- Checks -----------------------------------------------------------------
[ -x "$LICPD" ] || die "$LICPD missing or not executable"
[ -f "$CONF" ] || die "$CONF missing"
[ -x "$RESET" ] || die "$RESET missing or not executable"
if grep -q '^test_device *= *<' "$CONF"; then
    die "fill in test_device in $CONF: <DevAddr>:<NwkSKey> from ChirpStack (device > Activation)"
fi
if pidof licpd >/dev/null 2>&1; then
    die "licpd is already running (pid $(pidof licpd))"
fi

# ---- 1. Board clock (the RTC is not set on the bench) ----------------------------
if [ $# -ge 1 ]; then
    date -u -s "@$1" >/dev/null || die "cannot set the clock to $1"
fi
echo "board time (UTC): $(date -u '+%Y-%m-%d %H:%M:%S')"
LOG="licpd-$(date +%Y%m%d-%H%M%S).log"

# ---- 2. lora_pkt_fwd uses the same SX1302 over SPI: stop it -------------------
if pidof lora_pkt_fwd >/dev/null 2>&1; then
    echo "stopping lora_pkt_fwd"
    killall lora_pkt_fwd
    sleep 1
    if pidof lora_pkt_fwd >/dev/null 2>&1; then
        killall -9 lora_pkt_fwd
        sleep 1
    fi
fi

# ---- 3. Device nodes ------------------------------------------------------------
# libloragw reads the card's temperature sensor on /dev/i2c-10.
ln -sf /dev/i2c-1 /dev/i2c-10 || die "cannot link /dev/i2c-10 to /dev/i2c-1"
SPI=$(sed -n 's/^sx1302_spi *= *\([^ #]*\).*/\1/p' "$CONF" | tail -n 1)
[ -e "$SPI" ] || die "SPI device $SPI (sx1302_spi in $CONF) does not exist"

# ---- 4. Card reset and power ----------------------------------------------------
"$RESET" stop >/dev/null 2>&1 # clear GPIO exports left by an earlier run
"$RESET" start || die "$RESET start failed"

cleanup() {
    "$RESET" stop >/dev/null 2>&1
    echo "card reset; log kept in $(pwd)/$LOG"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# ---- 5. Storage ------------------------------------------------------------------
mkdir -p "$DATA_DIR" || die "cannot create $DATA_DIR"

# ---- 6. LICPD (log on screen and in $LOG) ----------------------------------------
echo "starting $LICPD -c $CONF $ARGS (Ctrl-C to stop)"
# shellcheck disable=SC2086 # ARGS is a list of options
"$LICPD" -c "$CONF" $ARGS 2>&1 | tee -i "$LOG"
