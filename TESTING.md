# GE8322 bring-up test status

This page separates tests of the local Mesa `pvr` ICD from tests of the
independent vendor-HAL bridge. Results are from an SM-A032F (SC9863A), Android
14, 32-bit ARM userspace, GE8322 BVNC `22.86.104.218`, vendor DDK
`1.18@6267915`. They describe an experimental bring-up, not production
readiness or Vulkan conformance.

## Test results

| Test | Mesa pvr ICD | Vendor-HAL bridge |
|---|---|---|
| ICD load / physical-device enumeration | Pass; identifies PowerVR Rogue GE8322 | Pass |
| `vkCreateDevice` | Pass | Pass |
| Dummy HWRT dataset, RGXTA3D func 16 | Pass; kernel returns handles `0x53` and `0x54` in the captured run | Vendor func 16 captures succeeded |
| Queue submit | Fail: RGXTQ func 3 ioctl returns `-1`, `errno=22` (`EINVAL`); `pvr-smoke` reports `vkQueueSubmit` failure `-4` | Vendor bridge `pvr-smoke` has passed on its supported path |
| `vkcube` on Termux:X11 `:1` | Fail: swapchain ioctl ID 11 / func 2 returns `EINVAL`; aborts before verified rendering | Pass; visible cube verified |
| Render/readback | Partial: offscreen Vulkan triangle draws produce full-frame pixel coverage on 64x64/128x128/256x256 (2026-12-31, local Mesa build). Clear-only linear-image path still not working. | Vendor clear-only render/readback passed; not a Mesa result |
| Full `vkmark` suite | Not run: Mesa queue-submit and swapchain paths are blocked | Pass; score 60, each scene 60 FPS with FIFO/vsync |
| OpenGL ES pbuffer | Zink starts but caps at GL 2.1 (vendor ICD has no `VK_EXT_transform_feedback`) and crashes on the first draw | Pass via libhybris + vendor EGL/GLES; GE8322 renderer, GLES 3.2, readback `64 128 191 255` |
| OpenGL ES X11 smoke probe | Mesa path not tested | Pass via libhybris + vendor EGL/GLES; GE8322 renderer, X window visible, readback `64 128 191 255` |
| `glmark2-es2-x11 --validate` via vendor GLES | Mesa path not tested | Pass: reports GE8322, validates scenes, exits 0 |
| `glmark2-es2-x11` timed scene via vendor GLES | Mesa path not tested | Pass: renders visible GE8322 scenes, `--run-forever` and one-shot both exit 0 |
| `glmark2-es2 --off-screen --validate` via default EGL | Reports Mesa llvmpipe | Most validation cases pass; software GLES, not GE8322 |
| Desktop OpenGL (`glx-probe`, GLX window) via GL4ES | Mesa llvmpipe only | Pass: `GL4ES using PowerVR Rogue GE8322`, GL 2.1, correct readback, exit 0 |
| `glmark2 --benchmark build` (GLX) via GL4ES | llvmpipe ~43 | Pass: GE8322 ~74 at 480x320, exit 0 (~25 vs ~74 on `shading`) |
| Vendor GLES X11 without `LD_PRELOAD` | n/a | Pass: GE8322, score 212; ctype repair is inside `libEGL` |
| Whole XFCE session with `desktop/bin/gpu-env` | n/a | Pass: every child inherits the vendor GPU environment; no preload |
| OpenCL compute via vendor `libPVROCL.so` | Mesa rusticl only | Pass: PowerVR platform, GE8322 device, OpenCL 3.0 (OpenCL C 1.2), kernel result `11 22 33 44`, 3/3 runs |
| OpenCL through the generated `libOpenCL.so.1` shim | n/a | Pass: an ordinary client that links `-lOpenCL` runs a kernel on the GE8322 |
| Vulkan presentation through `desktop/bin/gpu-env` | n/a | Pass: `vkcube` selects GE8322 and exits 0 with no `LD_PRELOAD` |
| Three consecutive `vkcube` runs through `gpu-env` | n/a | Pass: 3/3 exit 0, no teardown regression |
| VA-API driver probe (`va-probe`) | n/a | Pass: driver opens through libva, reports H264Main/H264High/H264ConstrainedBaseline/HEVCMain/VP9Profile0 VLD |
| VA-API H.264 decode, 640x480, bf=3 | n/a | Pass: 3/3 runs bit-exact against FFmpeg's software decode |
| VA-API H.264 decode, 1080p, bf=3 | n/a | Pass: 3/3 runs bit-exact (`FULL=1`) |
| VA-API HEVC decode, 640x480, bf=0 and bf=3 | n/a | Pass: 3/3 runs each, bit-exact against FFmpeg's software decode |
| VA-API HEVC decode, 1080p, bf=3 | n/a | Pass: 3/3 runs bit-exact (`FULL=1`) |

`vulkaninfo --summary` reported API `1.2.363`, device `PowerVR Rogue GE8322`,
and conformance version `1.4.3.3`. The latter is a driver-reported property,
not a CTS result. `vkCreateDevice` and HWRT initialization demonstrate
initialization only; they do not establish GPU rendering or OpenGL support.

## Verification matrix

`scripts/verify-all.sh` runs the whole device matrix and is the gate for every
change: it pushes `scripts/verify-all-device.sh` to the phone, runs it as root,
and pulls the device-side log with retries, so a Wi-Fi ADB drop under load does
not lose the results.

```sh
scripts/verify-all.sh
FULL=1 scripts/verify-all.sh          # adds glmark2
ADB_SERIAL=<device-serial> scripts/verify-all.sh
```

When `ADB_SERIAL` is unset the driver uses the only device `adb devices`
reports as online, which avoids the wireless port rotating between sessions.

The matrix covers: chroot and Android bind mounts, the X server and a client
handshake, the vendor GLES pbuffer and X11 probes, the EGL platform probe
(`EGL_EXT_platform_base` / `EGL_EXT_platform_x11` advertisement plus
`eglGetPlatformDisplayEXT` and `eglCreatePlatformWindowSurfaceEXT`), the
desktop OpenGL baseline renderer, the GL4ES desktop path on the vendor GPU, the
Zink screen (with `SYSVK_ENABLE_RB2=1`; it must still start and still report
GL 2.1, with the first-draw crash recorded as XFAIL), the
vendor Vulkan ICD (`vulkaninfo`, compute submit, presentation), the vendor
OpenCL driver and its forwarding shim, hardware H.264/HEVC/MPEG-4/H.263
encoding, hardware decoding of all five supported codecs plus I420 output, repeated
vendor OMX handle creation/free (the libhybris TLS fix), the VA-API driver probe
and H.264 and HEVC decodes compared bit-exactly with software, and the XFCE
session.

Each decode check encodes three flat 320x240 frames on the device, decodes them
through `omx-dec`, and requires exactly `3 * 115200` bytes of NV12 (or I420).
VP9 is fed the committed IVF fixture in `encoders/testdata/` because the device
has no VP9 encoder.

The VA-API checks are different: each encodes 12 frames at 640x480, decodes the
same stream twice — once in software and once through `ffmpeg -hwaccel vaapi` on
the `pvr` driver — and requires the two NV12 outputs to be byte-identical. Only
that catches a picture delivered to the wrong surface, which is what the startup
port reconfiguration used to cause. There is one for H.264 with three B-frames,
and two for HEVC: three B-frames, and none at all. The HEVC pair is what pins
`sps_max_num_reorder_pics` — a single value cannot satisfy both.

With `FULL=1` the current matrix is **37/37 PASS, 0 FAIL, 1 XFAIL** (the default
run is **34/34 PASS, 0 FAIL, 1 XFAIL**; `FULL=1` adds the 1080p H.264 and HEVC
VA-API decodes and the one-shot `glmark2`). Checks that are tracked as known
limitations report `XFAIL` and do not fail the run. Logs are written under
`/tmp/mesa-pvr-logs/`, never into the repository.


## Evidence and reproduction

The original device logs are local research artifacts and are not included in
this repository. Relevant host-side logs from the test session were:

- `/tmp/mesa-pvr-logs/mesa-hwrt2-retry.log` — Mesa `vulkaninfo --summary`; shows
  dummy HWRT creation and device enumeration.
- `/tmp/mesa-pvr-logs/pvr-smoke-mesa.log` — Mesa `pvr-smoke`; shows successful device
  creation followed by RGXTQ func 3 `EINVAL` and failed queue submission.
- `/tmp/mesa-pvr-logs/vkcube-mesa2.log` — Mesa `vkcube`; selects Xlib then segfaults.
- `/tmp/mesa-pvr-logs/pvr-renderpass-clear-trace.log` — vendor-HAL clear-only
  capture; do not use as evidence of Mesa rendering.

On the test phone, with the Mesa ICD deployed in the approved
`/opt/pvr-bridge` bundle and the documented private chroot mounts active, run
the enumeration test as:

```sh
VK_ICD_FILENAMES=/opt/pvr-bridge/share/vulkan/icd.d/powervr_mesa_ge8322.json \
PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 vulkaninfo --summary
```

The Mesa smoke and presentation tests use the same ICD and opt-in override:

```sh
VK_ICD_FILENAMES=/opt/pvr-bridge/share/vulkan/icd.d/powervr_mesa_ge8322.json \
PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 pvr-smoke

DISPLAY=:0 \
VK_ICD_FILENAMES=/opt/pvr-bridge/share/vulkan/icd.d/powervr_mesa_ge8322.json \
PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 vkcube --c 120
```

Run these inside the Kali chroot with Android device nodes, `/sys`, runtime
libraries, and `/opt/pvr-bridge` configured as described in
[bridge/README.md](bridge/README.md). Use a clean environment to avoid
accidentally selecting the vendor ICD or preloading the bridge layer.

## What is missing

1. **RGXTQ func 3 ABI:** recover exact DDK 1.18 input/output sizes, field order,
   pointer widths, nested user-pointer copying, and returned fence semantics.
   Compare a successful vendor submission against Mesa. The existing vendor
   graphics-pipeline crash may prevent obtaining a comparable draw submission;
   find a minimal safe vendor workload before relying on it.
2. **Safe submission validation:** after the ABI is independently checked,
   test the smallest no-op or clear workload first, capture ioctl arguments and
   return values, then verify completion/fence behavior. Stop on a device reboot
   and collect pstore before another attempt.
3. **Mesa rendering and readback:** demonstrate successful queue submission,
   offscreen clear, synchronization, and readback before testing WSI.
4. **X11 WSI:** diagnose Mesa `vkcube` after queue submission works; test
   Termux:X11 separately from KeX/Xtigervnc.
5. **OpenGL:** Zink starts on the vendor ICD (Phase 2 added the
   `VK_EXT_robustness2` shim and an empty-submit workaround) but is capped at
   GL 2.1 because the vendor Vulkan driver has no `VK_EXT_transform_feedback`,
   and it crashes on the first draw; Mesa `pvr` still fails device
   initialisation against `pvrsrvkm`. See
   [opengl/zink-gate.md](opengl/zink-gate.md). Desktop GL 2.1 is delivered by
   GL4ES on vendor GLES instead.
6. **Build reproducibility:** automate target-ABI usclib generation, rebuild
   from documented sources, remove temporary `PVRDBG` logging, and retest the
   vendor `sysvk` baseline.
7. **Coverage:** verify cleanup/lifetimes, display-buffer map/unmap, transfer
   and compute submit ABIs, validation layers, repeated runs, and stress only
   after basic rendering is stable.

Do not retry a kernel call known to panic on error until its ABI and payload are
verified offline. Keep proprietary blobs, firmware, kernel modules, and derived
vendor code out of published artifacts. Do not describe this as working Mesa
OpenGL or a first-of-its-kind result without sufficient evidence.

## Latest phone retest

On 2026-10-26, the checks were repeated over ADB. The vendor `pvr-smoke`
passed and read back `64 128 191 255`. Mesa `vulkaninfo --summary` exited
successfully (with an `XDG_RUNTIME_DIR` warning) and identified the GE8322.
Mesa `pvr-smoke` again failed at RGXTQ func 3 with `EINVAL`.

Termux:X11 display `:0` was stale and refused new clients. Starting a fresh
display `:1` from the Termux terminal made `xdpyinfo` succeed. The chroot also
needed its existing `/dev/binderfs` directory bind-mounted from Android; this
resolved the vendor WSI error `Binder driver '/dev/binder' could not be
opened`. With these two fixes, vendor `vkcube --c 120` exited 0, and a live
vendor cube was observed on the phone screen. This is the vendor-HAL control,
not Mesa rendering.

On display `:1`, Mesa `vkcube --c 120` created the device and dummy HWRT, then
failed swapchain setup: bridge ioctl ID 11 / func 2 returned `EINVAL` twice,
and `vkcube` aborted at `demo_prepare_swapchain`. Mesa still has no verified
rendered output. Queue submit is independently blocked by RGXTQ func 3 `EINVAL`
in `pvr-smoke`.

The same day, `vkmark` 2025.01-1 (ARMHF) was staged with its runtime libraries
under the phone's `/opt/pvr-bridge/vkmark` directory; no packages were
installed into Kali and no benchmark binaries or vendor files were added to
this repository. With Termux:X11 `:1`, the vendor-HAL ICD, XCB winsys, a
480x800 window, and FIFO presentation, the complete default suite completed:

```text
[vertex] device-local=true: FPS: 60 FrameTime: 16.667 ms
[vertex] device-local=false: FPS: 60 FrameTime: 16.667 ms
[texture] anisotropy=0: FPS: 60 FrameTime: 16.667 ms
[texture] anisotropy=16: FPS: 60 FrameTime: 16.667 ms
[shading] shading=gouraud: FPS: 60 FrameTime: 16.667 ms
[shading] shading=blinn-phong-inf: FPS: 60 FrameTime: 16.667 ms
[shading] shading=phong: FPS: 60 FrameTime: 16.667 ms
[shading] shading=cel: FPS: 60 FrameTime: 16.667 ms
[effect2d] kernel=edge: FPS: 60 FrameTime: 16.667 ms
[effect2d] kernel=blur: FPS: 60 FrameTime: 16.667 ms
[desktop] <default>: FPS: 60 FrameTime: 16.667 ms
[cube] <default>: FPS: 60 FrameTime: 16.667 ms
[clear] <default>: FPS: 60 FrameTime: 16.667 ms
                                   vkmark Score: 60
```

This vendor score is capped by the selected FIFO/vsync mode and 60 Hz display;
it is not a peak-throughput measurement and is not a Mesa result. The host log
is `/tmp/mesa-pvr-logs/phone-vendor-vkmark-full.log` and is not part of the repo.

## 2026-12-31 local Mesa pvr 3D draw milestone (offscreen)

This is a separate, later local bring-up result for the **Mesa `pvr`** path
(not the vendor-HAL bridge). It does not supersede the queue-submit/WSI
blockers above; it records the first verified visible 3D pixel output from the
local Mesa GE8322 work.

Environment (sanitized): SM-A032F / GE8322 BVNC 22.86.104.218, Debian recovery
boot on device, local Mesa `pvr` build deployed as a test ICD, and
`PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1`.

| Test | Result |
|---|---|
| Offscreen Vulkan triangle 64x64 (`tri_color`) | Pass; full-frame coverage (`bbox=(0,0)-(63,63)`, 4096/4096 pixels changed) |
| Offscreen Vulkan triangle 128x128 (`tri_color`) | Pass; full-frame coverage (`bbox=(0,0)-(127,127)`, 16384/16384) |
| Offscreen Vulkan triangle 256x256 (`tri_color`) | Pass; full-frame coverage (`bbox=(0,0)-(255,255)`, 65536/65536) |
| Offscreen linear-image triangle (`vk-tri-linear`, 64x64) | Pass; command completed and produced a PPM image |
| Clear-only linear-image (`clear_only` / `clear_red`) | Not working yet; no visible pixel change observed |
| `vkcube --wsi display` | Segfault during display WSI setup on this device; also reproduced with the default system Vulkan stack, so not treated as a Mesa 3D-draw regression signal |

### Fixes behind this milestone

- PPP terminate clip used a 32px block size for all cores; GE8322 is a
  16x16-tile core and needs 16px terminate blocks (matching the dynamic
  region-clip path). The 32px value halved the terminated region on GE8322.
- Fragment `event_pixel_pds_code` defaulted to PDS heap EOT offset `0x80`,
  which produced no pixel output on GE8322. Programming `0x201` (addr 0x200,
  bit 0 set) produced output; the static EOT PDS code is mirrored at `0x200`.

### Interpretation

This proves basic Mesa `pvr` 3D draw/pixel output on GE8322 for simple
offscreen triangle cases. It does **not** prove correct clears, swapchain
presentation, desktop rendering, OpenGL/Zink, game compatibility, stability, or
performance.

## What works, what does not, and what remains unverified

### Verified working

- Vendor-HAL device enumeration and a clear/readback (`64 128 191 255`) via
  `pvr-smoke`.
- Vendor-HAL `vkcube` presentation on Termux:X11 display `:1`.
- The full vendor-HAL `vkmark` default scene suite on the GE8322, with the
  vsync-capped result above.
- The SPRD hardware H.264 and HEVC encoders through libhybris: 320x240,
  640x480 and 1280x720 streams produced from NV12/I420 input decode cleanly in
  `ffmpeg`, in file and pipe modes. The vendor software MPEG-4 and H.263
  encoders also produce decodable streams. There is no VP8 encoder component
  on this build.
- The SPRD hardware decoders through `omx-dec`: H.264, HEVC, MPEG-4, H.263 and
  VP9, at 320x240, 640x480 and 1280x720, with NV12 and I420 output. H.264,
  HEVC, H.263 and VP9 are bit-exact against FFmpeg's software decoder; MPEG-4
  luma is bit-exact and chroma differs by ±1 from rounding.
  See [encoders/README.md](encoders/README.md).
- The same SPRD decoders through a VA-API driver (`video/`), so unmodified
  VA-API clients such as FFmpeg decode on the GPU, for H.264 and HEVC. 320x240,
  640x480 (bf 0–3), 720p, 1080p, 1–5 B-frames, open-GOP, non-pyramid B and
  60-frame multi-GOP streams are bit-exact against FFmpeg's software decoder,
  and a mid-stream resolution change is handled. VP9 is not verified end to end.
- Mesa ICD enumeration, device creation, and dummy HWRT initialization only.

### Known failures and blockers

- Mesa RGXTQ func 3 queue-submit ioctl fails with `EINVAL`. Its exact DDK 1.18
  32-bit-user/64-bit-kernel ABI, payload layout, pointer handling, and fence
  semantics are not yet established.
- Mesa swapchain setup on X11 fails at bridge ioctl ID 11 / func 2 with
  `EINVAL`; Mesa `vkcube` aborts before any verified frame is presented.
- No successful Mesa command submission, render, synchronization, or readback
  has been demonstrated. Mesa is not currently a usable renderer on this phone.
- No Mesa `vkmark` benchmark can be claimed until submission and WSI work.
- Kali's desktop has not been validated as GPU-rendered. The visible cube and
  benchmark use the separate vendor HAL, not Mesa.
- OpenGL/Zink is gated out on both paths. Zink now creates a screen on the
  vendor ICD, but the driver exposes no `VK_EXT_transform_feedback`, which GL
  3.0 and GLES 3.0 require, so the screen caps at GL 2.1; it also segfaults on
  the first draw. Mesa `pvr` fails device enumeration against the proprietary
  `pvrsrvkm` module. Desktop GL 2.1 is provided by GL4ES on vendor GLES; see
  [opengl/zink-gate.md](opengl/zink-gate.md). Do not infer Mesa OpenGL
  acceleration from Vulkan device enumeration or vendor results.
- Mainline Mesa `pvr` expects the `drm/imagination` kernel UAPI; this phone
  exposes proprietary `pvrsrvkm`. A compatible kernel DRM path or another
  maintainable interface is still a major prerequisite for upstream Mesa.
- GE8322 compiler/device-info and errata correctness, target-ABI usclib/NIR
  generation, validation, Vulkan CTS/conformance, stability, and performance
  remain incomplete or unverified.

### Next steps

1. Reconstruct and independently validate RGXTQ func 3 offline before making
   further kernel submissions; do not guess at payloads on the phone.
2. Fix and verify Mesa offscreen submit, clear, synchronization, and readback.
3. Diagnose the Mesa swapchain ioctl only after rendering works; then retry
   Mesa `vkcube` and a Mesa `vkmark` run.
4. Zink needs more than a newer DDK: GL 3.0 requires transform feedback, so
   either a vendor DDK exposing `VK_EXT_transform_feedback` (and a fix for the
   first-draw crash) or a Zink/Mesa stream-output emulation is required. The
   alternative remains `drm/imagination` plus a working Mesa `pvr`; then check
   the renderer string for the PowerVR GPU rather than `llvmpipe`/`softpipe`.
5. Only after those pass, test a lightweight desktop with compositing disabled
   first. Keep the working vendor ICD as fallback and do not replace global
   Vulkan/OpenGL libraries during bring-up.

The vendor baseline is a useful working fallback, not evidence that the Mesa
driver is fixed, upstreamed, conformant, or capable of rendering the Kali
desktop. No Mesa Vulkan CTS result or full desktop acceleration result is
available.

## OpenGL/GLES progress

The phone reports a vendor OpenGL ES 3.2 driver for the GE8322. A separately
staged libhybris EGL/GLES path in `/opt/pvr-bridge/opengl` can create a pbuffer
inside the Kali chroot, render a clear, and read back `64 128 191 255`; the
reported renderer is `PowerVR Rogue GE8322`. This is verified **vendor GLES**
execution and is not Mesa/Zink or desktop OpenGL.

The custom X11 probe now passes. Two independent faults were found:

1. glibc keeps its thread-local `__ctype_b` pointer at `thread pointer + 16`,
   which is also bionic `TLS_SLOT_OPENGL` (slot 4). Android's
   `/system/lib/libEGL.so` constructor stores a dispatch-table pointer in that
   slot, so Xlib's locale parser (`_XlcResolveLocaleName`) read a bionic pointer
   as a ctype table, treated every byte as `_ISspace`, and walked off the stack
   at `libX11 + 0x39886`. `run-x11-gles` now preloads
   `libhybris-ctype-fix.so`, which interposes `__ctype_b_loc` and restores a
   valid C-locale table.
2. The EGL config exposes a depth-32 visual on a depth-24 root, so
   `XCreateWindow` needs an explicit `border_pixel` and
   `background_pixmap = None` or the server returns `BadMatch`.

With both fixes the probe creates the window and surface, makes the context
current, reports `PowerVR Rogue GE8322` / GLES 3.2, reads back
`64 128 191 255`, and exits `PASS`. libhybris advertises
`HAL_PIXEL_FORMAT_BGRA_8888` on the non-drihybris blit path while the vendor
driver writes RGBA bytes, so `XPutImage` swapped red and blue until
`libhybris-x11-swap-red-blue.patch` added the byte swap. The vendor
`eglSwapBuffers` also returns `EGL_FALSE` with `eglGetError() == EGL_SUCCESS`
on some runs; the frame is already presented in `ws_finishSwap()`, so the probe
treats that combination as success.

The `glmark2-es2-x11` package was downloaded and extracted only into private
staging (not installed into Kali). With the `run-x11-gles` wrapper,
`HYBRIS_X11_DISABLE_SHM=1`, and the vendor GLES path, glmark2 reports GE8322 and
shows moving `build` and textured `texture` scenes visibly on Termux:X11. The
live build loop reports roughly 154–163 FPS; the texture scene reported 168
FPS. This confirms GLES drawing and X11 swaps with the XPutImage fallback.
Without disabling SHM, the first timed scene crashes because the current shim
does not check `shmat()` failure. One-shot runs used to segfault at shutdown;
`libhybris-egl-terminate-order.patch` fixes that (see below), and both windowed
and off-screen one-shot runs now exit 0. The regular
GLX `glmark2 --validate` and default-EGL `glmark2-es2 --off-screen --validate`
report Mesa `llvmpipe`, so those runs remain software-rendered. Proprietary
vendor libraries, the downloaded package, executables, and cores remain outside
this repository. See [opengl/README.md](opengl/README.md) for evidence and next
steps.

### One-shot teardown crash

Every GLES application used to die with `SIGSEGV` while exiting: windowed and
off-screen, with and without SHM, and on the null platform. The crash was
deterministic without a debugger (`rc=139` on 6/6 runs) and often disappeared
under `gdb` because it is timing-sensitive.

A core dump showed `PC` in an unmapped gap next to `libX11` and `LR` inside
`libIMGegl.so`, i.e. a call into memory that had been unmapped. Suppressing
`dlclose()` with `diagnostics/nodlclose.c` made 4/4 runs exit 0, which pointed
at `ws_Terminate()` in `hybris/egl/ws.c`: libhybris unloaded
`eglplatform_x11.so` *before* calling the vendor `eglTerminate()`, and the
vendor driver still calls window/buffer callbacks in that module while
terminating the display.

`patches/libhybris-egl-terminate-order.patch` moves the vendor `eglTerminate()`
ahead of `ws_Terminate()`. With it, windowed and off-screen `glmark2-es2`
runs exit 0 and the harness reports `PASS glmark2-oneshot`.

`diagnostics/tls-probe.c` also proved that the vendor driver writes bionic TLS
slots that alias glibc's thread-local data (`tp+16`, `tp+32`, `tp+52`). The
`tcb-restore` prototype did not fix this crash — the snapshot is taken after
glibc has already left a sentinel in that slot — but the aliasing remains a
latent hazard for long-running applications and is tracked separately.

## Hardware video encoders and decoders

On 2026-10-27 the vendor SPRD OpenMAX IL encoders were brought up inside the
Kali chroot through libhybris. `OMX.sprd.h264.encoder` and
`OMX.sprd.h265.encoder` use `/dev/sprd_vsp` and `/dev/ion`. Three Android 14
incompatibilities had to be handled: missing old `GraphicBufferMapper`
overloads and CFI hooks (supplied by a freestanding shim), an undersized
`AHandler` allocation in `libstagefrighthw.so` (widened from 56 to 120 bytes),
and a broken `AMessage::post` looper path (redirected to a synchronous
`onMessageReceived` call by rewriting one GOT slot).

Verified streams, pulled to a desktop and decoded with `ffmpeg`:

| Codec | Size | Input | Frames | Result |
| --- | --- | --- | --- | --- |
| H.264 | 320x240 | NV12 | 30 | decodes |
| H.264 | 640x480 | I420 | 25 | decodes |
| H.264 | 1280x720 | NV12 | 30 | decodes, ~470 KB |
| HEVC | 320x240 | NV12 | 30 | decodes |
| HEVC | 640x480 | I420 | 25 | decodes |
| HEVC | 1280x720 | NV12 | 30 | decodes, ~468 KB |
| MPEG-4 | 640x480 | I420 | 25 | decodes (software component) |
| H.263 | 640x480 | I420 | 25 | decodes (software component) |

The output is Constrained Baseline H.264 (no B-frames) and Main-profile HEVC.
The tool is `omx-enc` in `/opt/pvr-bridge/encoders/bin`, wrapped by
`omx-enc-env`, and accepts raw NV12/I420 on stdin or a file and writes an
elementary stream to stdout or a file, so it can be piped from/to `ffmpeg`.
`-c mpeg4` and `-c h263` drive the vendor's software components, not the VSP.
There is no VP8 encoder component on this build: the core registers only
`OMX.sprd.vpx.decoder`, and `libomx_vpxenc_hw_sprd.so` exports no OpenMAX
symbols, so `-c vp8` is rejected. Rate-control tuning and long-lived use in a
single process are not verified.
`OMX_FreeHandle`/`OMX_Deinit` are deliberately skipped because unloading the
vendor codec aborts in libhybris's TLS-module teardown; the one-shot CLI exits
instead.

On 2026-10-28 hardware decoding was added with `omx-dec`, reusing the same
libhybris bootstrap and `libstagefrighthw.so` patches. Streams were decoded on
the phone and compared byte for byte with FFmpeg's software decoder:

| Codec | Size | Frames | Output | Comparison |
| --- | --- | --- | --- | --- |
| H.264 | 320x240, 640x480, 1280x720 | 30/30/10 | NV12, I420 | bit-exact |
| HEVC | 320x240, 640x480, 1280x720 | 30/30/10 | NV12 | bit-exact |
| MPEG-4 | 320x240 | 30 | NV12 | luma bit-exact, chroma ±1 |
| H.263 | 320x240 | 30 | NV12 | bit-exact |
| VP9 | 320x240 | 30 | NV12 | bit-exact |

The vendor decoder needs a non-standard reconfiguration sequence. It never
completes `OMX_CommandPortDisable` (leaving the port in `PortInfo::DISABLING`,
so the matching `PortEnable` trips a vendor `CHECK_EQ`), and `FreeBuffer()`
asserts unless the component is in `Loaded`. `omx-dec` therefore performs the
full `Idle -> Loaded -> free all buffers -> allocate -> Idle -> Executing` reset
and rewinds submission to the most recent SPS (H.264/HEVC) or to the start of
the stream (MPEG-4/H.263/VP9). Input and output are interleaved because the
hardware decoder stops consuming input when its output buffers are full.

See [encoders/README.md](encoders/README.md) for the stack, patches, per-codec
framing, build and usage.

### VA-API on the vendor decoder (Phase 3)

`omx-dec` is a one-shot command-line tool. Ordinary applications do not speak
OpenMAX; they speak VA-API. `video/` adds `pvr_drv_video.so`, a VA-API driver
that translates H.264 and HEVC VLD buffers into the same vendor components, so
FFmpeg, mpv, GStreamer's `vah264dec`/`vahevcdec` and Chromium decode on the
GE8322 without any per-application change. Nothing is installed into the Kali
package database: the driver lives under `/opt/pvr-bridge/video` and
`va-pvr-env` selects it with `LIBVA_DRIVER_NAME=pvr` and `LIBVA_DRIVERS_PATH`.

| Fixture | Runs | Result |
| --- | --- | --- |
| H.264 320x240, bf=2 | 3 | bit-exact vs. software |
| H.264 640x480, bf=0/1/2/3 | 3 each | bit-exact vs. software |
| H.264 1920x1080, bf=3 | 3 | bit-exact vs. software |
| H.264 60 frames, 3 GOPs, bf=3 | 3 | bit-exact vs. software |
| H.264 320x240 → 640x480 mid-stream resize | 3 | bit-exact vs. software |
| HEVC 320x240 and 640x480, bf=0/1/2/3 | 3 each | bit-exact vs. software |
| HEVC 1280x720, bf=2 | 3 | bit-exact vs. software |
| HEVC 1920x1080, bf=3 | 3 | bit-exact vs. software |
| HEVC bf=4 and bf=5 | 3 each | bit-exact vs. software |
| HEVC 60 frames, 3 GOPs, bf=3 | 3 | bit-exact vs. software |
| HEVC open-GOP and non-pyramid B | 3 each | bit-exact vs. software |
| HEVC 320x240 → 640x480 mid-stream resize | 3 | bit-exact vs. software |

Four defects had to be fixed to make this reproducible rather than
intermittent:

- **Startup port reconfiguration raced the first picture.** The component opens
  with a 320x240 placeholder and raises `PortSettingsChanged` after parsing the
  sequence header. The first access unit was therefore submitted into a port
  that was about to be torn down, discarded, replayed, and its in-flight picture
  was emitted again after the rebuild — one duplicated frame and a stream off by
  one. `pvd_submit()` now hands the component the parameter sets alone on the
  first call and waits for the port to be rebuilt before the first picture
  arrives. The first announcement always performs the full `Idle → Loaded`
  cycle, even when the geometry already matches; ignoring it leaves the
  component stalled.
- **The pump held the decode lock while it waited.** `pvd_dequeue(..., 100 ms)`
  ran inside the lock, so a flush from `vaSyncSurface` or the teardown could
  starve for seconds, which is how the end of a B-frame stream turned into a
  hang. The pump now waits on the wrapper's condition variable and takes the
  decode lock only for the dequeue.
- **Two flushes could race.** A sync that gave up and the teardown could each
  queue an end-of-stream marker, and the second one carried a buffer the
  component already owned. Only one marker is ever in flight.
- **HEVC was told the wrong reorder depth.** VA-API carries no
  `sps_max_num_reorder_pics` and FFmpeg leaves `NoPicReorderingFlag` clear even
  for a stream with no reordering, so the first version wrote the DPB size
  instead. The vendor decoder takes that value as the number of pictures to hold
  before it emits anything: a stream with no B-frames then deadlocked against
  its own client, the 800 ms grace expired, the driver flushed, and the restart
  replayed the last GOP — the first pictures twice and the tail lost. Writing
  zero fixed that and broke every B-frame stream in the opposite direction, so
  the driver now infers the depth from the picture order count (zero until the
  count shows a reordering jump, then two). See
  [video/README.md](video/README.md#hevc-reorder-depth).

VP9 is implemented but not verified end to end: the chroot has no VP9 encoder
to build a fixture with. VA-API cannot express MPEG-4 or H.263 decode — FFmpeg
has no hwaccel for them — so those stay reachable only through `omx-dec`.

## XFCE and Minecraft on Termux:X11

On 2026-10-26, the existing Kali XFCE session was started on Termux:X11 display
`:1` without installing/removing Kali packages. The XFCE panel configuration
had an unavailable `null` plugin; removing that invalid panel entry allowed
the desktop to appear. On 2026-10-27 the session was reproduced: the chroot
inherits Android's SELinux policy, which has no D-Bus rules, so the session bus
denied every call until `desktop/selinux-off.c` was preloaded to make
libselinux report "disabled" for the session. The panel, desktop icons, window
manager, and Thunar then started; applets that need Android's system bus still
fail.

Terminals launched from the desktop closed immediately at first. The `su -c`
shell exported `SHELL=/system/bin/sh` and the glibc SELinux preload into the
session, so QTerminal started Android's shell and Android's linker rejected the
glibc shim (`library "libc.so.6" not found`). `desktop/start-xfce.sh` now sets
`SHELL=/bin/bash`, scopes the preload to `dbus-daemon`, and clears
`LD_PRELOAD` before starting XFCE; QTerminal then opens with a normal Kali bash
prompt. Prism Launcher 11.1.1 was open on the XFCE desktop; on 2026-10-27 only
that launcher was removed so a different Prism version can be installed, while
its private `user-data`, staged runtime and chroot were kept. Its title bar was
initially obscured by the top panel; moving the window below the panel restored
normal dragging.

The Prism `1.12.2` instance reached the **Play Demo** flow with a demo player
name. Launch was tested using the staged ARMHF Java 21 runtime, Prism's Java
compatibility bypass, and a 384 MiB maximum heap. It still exited before
rendering, with a Java security-provider stack trace and process exit code 2;
Prism reports that this instance requires Java 8. Therefore neither the
Minecraft menu nor 1.12.2 rendering on the GE8322 has been verified. See
[TERMUX-X11-DESKTOP.md](TERMUX-X11-DESKTOP.md) for the XFCE startup procedure,
window recovery, privacy boundary, and next steps.

This XFCE result means the desktop session is visible on Termux:X11; it is not
evidence that XFCE is GPU-rendered. With the session running,
`glmark2-es2-x11 --benchmark build --run-forever` rendered the GE8322 build
scene in a decorated XFCE window over the desktop, which combines the verified
vendor GLES path with a real window manager and X11 desktop. The desktop itself
still draws through X11, not the vendor GLES path. The separate vendor GLES and
Mesa results above remain distinct.
