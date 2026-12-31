# mesa-pvr-ge8322

Unofficial, experimental Mesa PowerVR (`pvr`) research for the PowerVR Rogue
GE8322 (BVNC `22.86.104.218`), targeting the Samsung Galaxy A03 Core
(`SM-A032F`).

> **Status:** experimental, incomplete Mesa `pvr` bring-up. A local Mesa
> adaptation can load the GE8322 ICD, enumerate the device, create a Vulkan
> device, and create the dummy HWRT dataset through the vendor DDK 1.18
> `pvrsrvkm` bridge. As of 2026-12-31, local offscreen Vulkan triangle draws
> produce visible full-frame pixel output on GE8322 (simple test cases only).
> It is **still not a working renderer** overall: clears, WSI/swapchain
> presentation, desktop/compositor paths, games, and OpenGL/Zink remain
> unproven or broken. Do not interpret the driver's reported conformance
> version as a conformance-test result.
>
> The separate vendor-HAL Vulkan bridge in [bridge/](bridge/) is a distinct,
> working path: its `pvr-smoke` succeeds and its `vkcube` presents through
> Termux:X11. A full vendor-driver `vkmark` run also completed at 60 FPS per
> scene (FIFO/vsync-capped). These results do not establish Mesa rendering or
> accelerated Kali desktop/OpenGL support. Do not confuse them with Mesa ICD
> results. Vendor GLES via libhybris renders and reads back an offscreen
> pbuffer, and the X11 window path works: `glmark2-es2-x11` identifies the
> GE8322, moving and textured scenes are visible on Termux:X11 (MIT-SHM
> disabled), and one-shot runs exit cleanly after the `eglTerminate` ordering
> fix. `libEGL` also advertises and implements the EGL platform API
> (`EGL_EXT_platform_base`, `EGL_EXT_platform_x11`), so applications that gate
> on `eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS)` use the platform path
> instead of falling back to `eglGetDisplay()`/GLX. Desktop OpenGL 2.1 is
> available through GL4ES on the vendor GLES driver
> (`GL4ES using PowerVR Rogue GE8322`, roughly 1.7x llvmpipe on `glmark2 build`
> and 3x on `shading` at 480x320), and the XFCE session exports that
> environment to every child. The vendor OpenCL driver also works through
> libhybris: it reports OpenCL 3.0 (OpenCL C 1.2) with 1 compute unit, runs real
> kernels, and a generated `libOpenCL.so.1` shim lets ordinary `-lOpenCL`
> applications reach the GPU. The SPRD video block also runs in hardware
> through the same libhybris stack: H.264/HEVC encode, and
> H.264/HEVC/MPEG-4/H.263/VP9 decode. H.264/HEVC/H.263/VP9 decode is bit-exact
> against FFmpeg; MPEG-4 matches luma exactly and chroma within ±1. See
> [encoders/README.md](encoders/README.md). The same H.264 and HEVC decoders are
> also reachable through a VA-API driver in [video/](video/), so unmodified
> VA-API clients (FFmpeg `-hwaccel vaapi`, mpv, GStreamer `vah264dec`/
> `vahevcdec`, Chromium) decode on the GPU with no per-application change;
> B-frame streams up to 1080p and a mid-stream resolution change are bit-exact
> against software, for both codecs. Mesa GLX still
> reports llvmpipe,
> and OpenGL 3.x/4.x is not available on this hardware. Phase 2 removed the
> original Zink blocker (`libsysvk` now supplies
> `VK_EXT_robustness2.nullDescriptor` and works around a vendor `vkQueueSubmit`
> crash on semaphore-only submits), so Zink starts — but the vendor Vulkan
> driver has no `VK_EXT_transform_feedback`, which GL 3.0 and GLES 3.0 require,
> so the screen caps at GL 2.1, and the vendor driver segfaults on Zink's first
> draw. Mesa `pvr` still cannot initialise against `pvrsrvkm`. See
> [opengl/zink-gate.md](opengl/zink-gate.md).

## Start here

- [GE8322.md](GE8322.md) — hardware details, current findings, blockers, roadmap
- [TESTING.md](TESTING.md) — verified Mesa/vendor test results, vkmark baseline,
  blockers, and ordered next tests
- [opengl/README.md](opengl/README.md) — vendor GLES/libhybris bring-up, smoke
  tests, X11 blocker, and next work
- [encoders/README.md](encoders/README.md) — SPRD hardware H.264/HEVC encoders,
  software MPEG-4/H.263 encoders, and hardware H.264/HEVC/MPEG-4/H.263/VP9
  decoders through libhybris, including the Android 14 shim and the two vendor
  patches
- [video/README.md](video/README.md) — VA-API driver (`pvr_drv_video.so`) on top
  of the SPRD H.264 and HEVC decoders, so unmodified VA-API applications decode
  on the GPU
- [TERMUX-X11-DESKTOP.md](TERMUX-X11-DESKTOP.md) — XFCE startup and Prism/Minecraft
  status on the phone's Termux:X11 display
- [bridge/README.md](bridge/README.md) — vendor Vulkan HAL → libhybris →
  WSI layer → X11 bridge
- [ge8322/vendor-features.md](ge8322/vendor-features.md) — decoded vendor DDK
  feature and errata data
- [ge8322/decode_vendor_bvnc.py](ge8322/decode_vendor_bvnc.py) — reproducer for
  the vendor table decode

## Important policy note

Mesa's PowerVR team declines LLM-generated contributions to `src/imagination`.
This repository contains research notes and tooling only; any Mesa driver
changes must be authored by a human contributor under the project's normal
policy:

- [Mesa PowerVR contribution policy](https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/imagination/README.md#contribution-policy)
- [Mesa AGENTS.md](https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/AGENTS.md)

## Mesa upstream

This is an independent research repository, not a Mesa source tree. The Mesa
source is at [gitlab.freedesktop.org/mesa/mesa](https://gitlab.freedesktop.org/mesa/mesa).
Mesa is licensed under the MIT license; see the upstream
[licenses directory](https://gitlab.freedesktop.org/mesa/mesa/-/tree/main/licenses).

Vendor blobs, firmware, and kernel modules are not included.
