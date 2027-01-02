# GE8322 real-Mesa on-screen demos (fb presenter)

Small, device-side Vulkan demos used during the PowerVR GE8322 (BVNC
`22.86.104.218`) real-Mesa bring-up. These render with the Mesa `pvr` Vulkan
driver offscreen and then blit the rendered image to the Linux framebuffer, so
they work without a display/window-system WSI.

This is **experimental bring-up material**, not a stable runtime or conformance
claim.

## Files

- `vkcube_fb.c` - rotating cube rendered offscreen by Mesa PVR, then blitted to
  `/dev/fb0` (fb presenter). This avoids the `vkcube --wsi display` crash seen on
  this setup. Uses precompiled cube SPIR-V shaders (`cube.vert.spv` /
  `cube.frag.spv`).
- `vk_tri_fb.c` - simpler triangle fb-blit demo (linear RGBA8 render target,
  host-visible). Useful for bring-up/sanity checks.
- `test_2frames.c` - tiny 2-frame (or N-frame) draw+submit+wait reproducer used
  to debug the multi-frame ghost-fence / `DEVICE_LOST` issue.
- `run-vkcube-onscreen.sh` - convenience wrapper that sets the Mesa PVR env and
  runs `vkcube_fb`.

Not included here: `fb2kms` / `kmsrestore` (small KMS helper binaries/sources
used in some on-screen runs); they were ephemeral on the test device and were
not captured in this commit. `vkmark` native/headless runs worked separately;
on-screen `vkmark` presentation used the `fb2kms`/fb presenter path.

## Build (on the target device, aarch64)

```sh
# vkcube_fb (needs cube.vert.spv / cube.frag.spv available)
cc -O2 -o vkcube_fb vkcube_fb.c -lvulkan -lm

# vk_tri_fb (needs tri.vert.spv / tri.frag.spv available)
cc -O2 -o vk_tri_fb vk_tri_fb.c -lvulkan -lm

# test_2frames
cc -O2 -o test_2frames test_2frames.c -lvulkan
```

Shader lookup is configurable (see source): `vkcube_fb` checks `CUBE_VERT` /
`CUBE_FRAG` then `/tmp` then `/root/persist`; `vk_tri_fb` checks `TRI_VERT` /
`TRI_FRAG` then common local paths.

## Run (real Mesa PVR)

```sh
export VK_ICD_FILENAMES=/opt/vk-a64/pvr_icd.json
export PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1
export PVR_NO_LAYER=1
export PVR_ZS_BUFFER=1
export PVR_FORCE_SPM_FLAG=1

# 480x480, 300 frames (0 = run forever)
./run-vkcube-onscreen.sh 480 480 300

# or directly
./vkcube_fb 480 480 300
./vk_tri_fb 480 480 30
./test_2frames 2
```

`vkcube_fb` / `vk_tri_fb` blit to `FB_DEV` (default `/dev/fb0`). The render size
can be smaller than the framebuffer; the image is centered.

## Notes

- These exercise the **real Mesa PVR** Vulkan driver, not the vendor Vulkan shim.
- The driver is incomplete/unstable; expect crashes/hangs/incorrect rendering
  outside the tested cases.
- `vkcube_fb` tolerates a `DEVICE_LOST` on later re-submits by keeping the last
  rendered frame on screen (a bring-up quirk); a clean run renders frames and
  shows a non-black image.
- No device identifiers, credentials, vendor firmware/blobs, or private logs are
  included.
