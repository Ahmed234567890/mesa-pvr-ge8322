#!/bin/bash
# Build the VA-API driver and its tools inside the Kali chroot.
#
# The driver is a normal ARM shared object: it links against libva, libdl and
# pthread and talks to the vendor OpenMAX decoder through libhybris at run
# time, so it is compiled on the phone, in the chroot, where libva headers and
# the OMX headers already are.  Nothing here needs the host cross compiler.
#
# Host requirements:
#   - adb with the phone connected (set SERIAL to pick a device)
#   - root and the Kali chroot at /data/local/nhsystem/kali-armhf
#   - the OMX headers staged by encoders/build-omx-enc.sh
#
# Environment:
#   ADB      adb binary     (default: adb)
#   SERIAL   device serial  (default: adb's only device)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ADB=${ADB:-adb}
CHROOT=/data/local/nhsystem/kali-armhf

adb_cmd() {
    if [ -n "${SERIAL:-}" ]; then
        "$ADB" -s "$SERIAL" "$@"
    else
        "$ADB" "$@"
    fi
}

echo "== pushing sources =="
adb_cmd push "$HERE/src/va-pvr.c" /data/local/tmp/va-pvr.c
adb_cmd push "$HERE/src/omx-video-dec.c" /data/local/tmp/omx-video-dec.c
adb_cmd push "$HERE/src/omx-video-dec.h" /data/local/tmp/omx-video-dec.h
adb_cmd push "$HERE/src/pvd-probe.c" /data/local/tmp/pvd-probe.c
adb_cmd push "$HERE/src/va-probe.c" /data/local/tmp/va-probe.c
adb_cmd push "$HERE/phone/build-vaapi.sh" /data/local/tmp/build-vaapi.sh

echo "== building inside the chroot =="
adb_cmd shell "su -c 'sh /data/local/tmp/build-vaapi.sh'"

echo "== installing wrappers =="
adb_cmd push "$HERE/va-pvr-env" /data/local/tmp/va-pvr-env
adb_cmd shell "su -c 'mkdir -p $CHROOT/opt/pvr-bridge/video/bin && cp /data/local/tmp/va-pvr-env $CHROOT/opt/pvr-bridge/video/bin/va-pvr-env && chmod 755 $CHROOT/opt/pvr-bridge/video/bin/va-pvr-env'"

echo "done: /opt/pvr-bridge/video/{lib/dri/pvr_drv_video.so,bin/{va-pvr-env,va-probe,pvd-probe}} (inside Kali)"
