#!/usr/bin/env bash
# Host-side driver for the GE8322 verification matrix.
#
# Usage:
#   scripts/verify-all.sh
#   FULL=1 scripts/verify-all.sh
#   ADB_SERIAL=<device-serial> scripts/verify-all.sh
#
# The device writes its own log to /data/local/tmp/verify-all.log and the host
# pulls it afterwards.  That way a Wi-Fi ADB drop under load loses the console
# but not the results.
set -u

# Wireless ADB rotates its port on reconnect, so pick the only online device
# when ADB_SERIAL is not given.
if [ -z "${ADB_SERIAL:-}" ]; then
    ADB_SERIAL=$(adb devices | awk '$2 == "device" { print $1; exit }')
fi
: "${ADB_SERIAL:?Set ADB_SERIAL, or connect one device with adb connect}"

ROOT=$(cd -- "$(dirname -- "$0")/.." && pwd)
OUT_DIR=${OUT_DIR:-/tmp/mesa-pvr-logs}
FULL=${FULL:-0}
DEV_LOG=/data/local/tmp/verify-all.log
LOG="$OUT_DIR/verify-all-$(date +%Y%m%d-%H%M%S).log"
ADB=(adb -s "$ADB_SERIAL")

mkdir -p "$OUT_DIR"

{
    echo "host: $(uname -srm)"
    echo "repo: $ROOT"
    echo "head: $(git -C "$ROOT" log --oneline -1 2>/dev/null || echo unknown)"
    if [ -n "$(git -C "$ROOT" status --porcelain 2>/dev/null)" ]; then
        echo "warning: working tree is dirty"
    fi
    echo
} | tee "$LOG"

"${ADB[@]}" wait-for-device
"${ADB[@]}" push "$ROOT/scripts/verify-all-device.sh" \
    /data/local/tmp/verify-all-device.sh >/dev/null || {
    echo "push failed" | tee -a "$LOG"
    exit 1
}

# VP9 has no byte-level frame delimiter, so the device needs a small IVF
# fixture for the hardware decode check.
if [ -f "$ROOT/encoders/testdata/vp9-320x240-3f.ivf" ]; then
    "${ADB[@]}" push "$ROOT/encoders/testdata/vp9-320x240-3f.ivf" \
        /data/local/tmp/vp9-320x240-3f.ivf >/dev/null 2>&1 || true
fi

# Run detached from the ADB console; the log file is the source of truth.
"${ADB[@]}" shell "su -c 'rm -f $DEV_LOG; FULL=$FULL sh /data/local/tmp/verify-all-device.sh > $DEV_LOG 2>&1; echo rc=\$? >> $DEV_LOG'" \
    >/dev/null 2>&1

# The link can drop while the device is still running the matrix.
"${ADB[@]}" wait-for-device

pulled=0
for _ in $(seq 1 40); do
    if "${ADB[@]}" pull "$DEV_LOG" "$LOG.device" >/dev/null 2>&1; then
        pulled=1
        break
    fi
    sleep 3
done

if [ "$pulled" -ne 1 ]; then
    echo "could not pull $DEV_LOG from the device" | tee -a "$LOG"
    exit 1
fi

cat "$LOG.device" >>"$LOG"
cat "$LOG.device"

rc_line=$(sed -n 's/^rc=//p' "$LOG.device" | tail -n 1)
rm -f "$LOG.device"

echo
echo "log: $LOG"
exit "${rc_line:-1}"
