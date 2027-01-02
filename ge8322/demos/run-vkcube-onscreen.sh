#!/bin/sh
set -eu

# Vulkan cube rendered offscreen by PVR Mesa (GE8322) and blitted to /dev/fb0.
# Stock vkcube --wsi display segfaults on this system (vulkan-tools display-WSI bug),
# so this uses a small fb-blit presenter instead.

export VK_ICD_FILENAMES=${VK_ICD_FILENAMES:-/opt/vk-a64/pvr_icd.json}
export PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=${PVR_I_WANT_A_BROKEN_VULKAN_DRIVER:-1}
export PVR_NO_LAYER=${PVR_NO_LAYER:-1}
export PVR_ZS_BUFFER=${PVR_ZS_BUFFER:-1}
export PVR_FORCE_SPM_FLAG=${PVR_FORCE_SPM_FLAG:-1}

W=${1:-480}
H=${2:-480}
FRAMES=${3:-300}

# Ensure shaders exist in /tmp (binary defaults to /tmp paths).
[ -f /tmp/cube.vert.spv ] || cp /root/persist/cube.vert.spv /tmp/cube.vert.spv
[ -f /tmp/cube.frag.spv ] || cp /root/persist/cube.frag.spv /tmp/cube.frag.spv

exec /root/persist/vkcube_fb "$W" "$H" "$FRAMES"
