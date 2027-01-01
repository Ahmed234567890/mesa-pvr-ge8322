# pvrsrvkm (DDK 1.18, 4.14.199) GE8322: ghost RGX kick fence fds / frame-2 DEVICE_LOST

Device/kernel (repro context): Samsung A032F Exynos 850, `Linux 4.14.199-27418755-abA032FXXS9CZA2 aarch64`, PowerVR BXS-4-64 GE8322 (`BVNC 22.86.104.218`), recovery Debian boot over SSH. Real Mesa PVR Vulkan (`libvulkan_powervr_mesa.so`, ICD `/opt/vk-a64/pvr_icd.json`) with `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 PVR_NO_LAYER=1 PVR_ZS_BUFFER=1 PVR_FORCE_SPM_FLAG=1`.

This note records a **device-local kernel-module debug/fix** for a fence-fd bug that broke multi-frame Mesa submits. It does **not** include proprietary firmware/blobs, device identifiers beyond the kernel/build strings above, or private logs.

## Symptom

- Single-frame real-Mesa draw worked.
- A 2-frame render (`/tmp/test_2frames 2`, draw+submit+wait loop) failed: frame 1 submit/wait `VK_SUCCESS` (misleading), frame 2 submit returned `VK_ERROR_DEVICE_LOST`.
- `RGXKickTA3D2` bridge returned `error=0` with `update_fence=10 update_fence_3d=11` (raw 12-byte ret matched the DDK 1.18 layout), but fds 10/11 were **not** present in `/proc/self/fd` immediately after the ioctl (EBADF on fcntl/dup/readlink). No userspace `close()` of those fds was observed.

## Why Mesa surfaced DEVICE_LOST

- `pvr_srv_job_null.c` merges wait sync fds with `sync_accumulate()`. Because the returned kick fence fd was a ghost (EBADF), the merge path dropped it and the queue signal sync ended up as `fd=-1`/treated as signaled.
- Frame 1 therefore *appeared* to complete without a real GPU-fence wait.
- Frame 2 waited on the bad stored last-job signal fd; `sync_wait()`/poll saw the invalid fd (`EINVAL`/`POLLNVAL`) and Mesa reported `VK_ERROR_DEVICE_LOST`.

## Kernel root cause (pvrsrvkm.ko, DDK 1.18)

Module: `.../extra/android/pvrsrvkm.ko` (vermagic `4.14.199-27418755-abA032FXXS9CZA2 ... aarch64`), `.text` runtime VA base observed as `0xffffffb7a1b0bf30`.

Path (from disassembly + dmesg + kprobe confirmation on device):

1. `PVRSRVBridgeRGXKickTA3D2` -> `PVRSRVRGXKickTA3DKM` creates output fences via `SyncCheckpointCreateFence` (vtable `.bss+0xa50 -> +8 = pvr_sync_create_fence`, `.text+0x925bc`).
2. `pvr_sync_create_fence` reserves an fd (`get_unused_fd_flags`), creates the pvr fence + `sync_file`, stores the **fd number** and sync_file/checkpoint pointers into the bridge output, then returns success. It intentionally does **not** `fd_install()` (reserve-then-finalise design). On error it `put_unused_fd()`.
3. `PVRSRVRGXKickTA3DKM` copies those fd numbers into the kick return, then calls `SyncCheckpointFinaliseFence()` twice (`.text+0x3dc90`, vtable +24 = `pvr_sync_finalise_fence`, `.text+0x929d8`) and **ignores both return values**.
4. `pvr_sync_finalise_fence` is supposed to `dma_fence_enable_sw_signaling()` then `fd_install(fd, sync_file->file)`. It first validates the fence by reading `fence = *(sync_file + 72)` and checking `fence->ops == pvr_fence_ops || pvr_fence_foreign_ops`.
5. **On this Samsung 4.14.199 kernel the `sync_file` fence pointer is at offset +88, not +72.** The code reads the wrong field (a sync_file-internal self/list field), rejects a valid pvr fence, logs `pvr_sync_file: pvr_sync_finalise_fence: Fence not a pvr fence`, returns `PVRSRV_ERROR_INVALID_PARAMS`, and **skips `fd_install()`** (and does not clean up the reserved fd on that path).
6. `SyncCheckpointFinaliseFence()` logs `pfnFenceFinalise ... PVRSRV_ERROR_INVALID_PARAMS ... SyncCheckpointFinaliseFence() [796]`; the kick path ignores it and returns success + the stale reserved fd numbers. Userspace gets ghost fds.

`pvr_sync_rollback_fence_data` (`.text+0x92904`) had the same hardcoded +72 fence-pointer load, so rollback was also broken on this layout.

## The fix (two instructions)

For this kernel/layout the two hardcoded loads must use offset +88 (`imm12 = 11`) instead of +72 (`imm12 = 9`):

| function | .text VA | file off (ko) | original | patched | meaning |
|---|---:|---:|---|---|---|
| `pvr_sync_finalise_fence` | `0x929f4` (+0x1c) | `0x92af8` | `80 26 40 f9` | `80 2e 40 f9` | `ldr x0,[x20,#72]` -> `ldr x0,[x20,#88]` |
| `pvr_sync_rollback_fence_data` | `0x9291c` (+0x18) | `0x92a20` | `22 24 40 f9` | `22 2c 40 f9` | `ldr x2,[x1,#72]` -> `ldr x2,[x1,#88]` |

Patch script (applies to an on-disk `.ko`): `ge8322/kernel/patch-pvrsrvkm-sync-fence-offset.py`.

### Live patch (when the module is in-use/permanent)

Because `pvrsrvkm` was loaded/permanent on the recovery boot, the fix was applied to the **live module text** in RAM (aarch64 `ldr` immediate is just the imm12 field) by locating the stable instruction pattern in physical RAM and changing that one byte per site. This took effect immediately (no reboot). The on-disk `.ko` was also patched for persistence across reloads/reboots.

## Verification

After the live patch (same real-Mesa env/ICD as above), with dmesg cleared:

- `test_2frames 2`: frame 1 submit/wait `VK_SUCCESS`, frame 2 submit/wait `VK_SUCCESS`, `OK 2 frames`.
- `dmesg` contained **no** `pvr_sync_finalise_fence: Fence not a pvr fence` / `SyncCheckpointFinaliseFence ... PVRSRV_ERROR_INVALID_PARAMS`.
- On-screen real-Mesa demo (`run-vkcube-onscreen.sh 480 480 600`, fb-blit presenter): completed 600 frames (and an earlier 120-frame run) with no device-lost.

## Status / caveats

- This is a **narrow, confirmed** fix for the ghost-fence-fd symptom on this exact kernel/module build. The proper upstreamable fix is to rebuild `pvrsrvkm` against the matching Samsung 4.14.199 kernel headers (so `struct sync_file` layout is correct) and to handle `SyncCheckpointFinaliseFence()` errors instead of ignoring them.
- The Mesa userspace side was still the earlier debug-instrumented build during this test (separate from this kernel fix); Mesa’s own GE8322 3D fixes remain the ones already documented in `ge8322/mesa-3d-draw-2026-12-31.md`.
- Do not treat the bad fd as “signaled” in userspace as a real fix: that hides the symptom but breaks GPU/CPU sync correctness.
