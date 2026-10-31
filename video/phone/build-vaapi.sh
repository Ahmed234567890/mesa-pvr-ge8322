#!/system/bin/sh
# Build the VA-API driver and its tools inside the Kali chroot from sources
# pushed to /data/local/tmp.  Runs on the phone, as root.
# See ../build-vaapi.sh for the host side.
set -eu
CHROOT=/data/local/nhsystem/kali-armhf

cp /data/local/tmp/va-pvr.c /data/local/tmp/omx-video-dec.c \
   /data/local/tmp/omx-video-dec.h /data/local/tmp/pvd-probe.c \
   /data/local/tmp/va-probe.c "$CHROOT/tmp/"

chroot "$CHROOT" /usr/bin/env -i HOME=/root PATH=/usr/bin:/bin /bin/sh -c '
set -e
mkdir -p /opt/pvr-bridge/video/src /opt/pvr-bridge/video/lib/dri \
         /opt/pvr-bridge/video/bin
cp /tmp/va-pvr.c /tmp/omx-video-dec.c /tmp/omx-video-dec.h \
   /tmp/pvd-probe.c /tmp/va-probe.c /opt/pvr-bridge/video/src/
cd /opt/pvr-bridge/video
gcc -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations \
    -fPIC -shared -Iinclude -I../encoders/include -Isrc \
    -o lib/dri/pvr_drv_video.so src/va-pvr.c src/omx-video-dec.c \
    -ldl -lpthread
gcc -O2 -g -Wall -I../encoders/include -Isrc \
    -o bin/pvd-probe src/pvd-probe.c src/omx-video-dec.c -ldl -lpthread
gcc -O2 -g -Wall -Wno-deprecated-declarations -Iinclude \
    -o bin/va-probe src/va-probe.c -l:libva.so.2 -l:libva-x11.so.2 -lX11
echo "== built =="
ls -l lib/dri/pvr_drv_video.so bin/pvd-probe bin/va-probe
'
