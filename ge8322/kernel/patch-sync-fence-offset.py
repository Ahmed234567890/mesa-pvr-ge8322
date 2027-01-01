#!/usr/bin/env python3
"""Patch pvrsrvkm.ko (DDK 1.18, Linux 4.14.199, GE8322/BXS-4-64) for the
sync_file fence-pointer offset mismatch.

Root cause
----------
On this Samsung 4.14.199 kernel, struct sync_file stores the dma_fence pointer
at offset +88, but this pvrsrvkm build reads it at +72 in
pvr_sync_finalise_fence() and pvr_sync_rollback_fence_data(). The ops check
then fails ("Fence not a pvr fence"), finalise returns
PVRSRV_ERROR_INVALID_PARAMS, and the reserved fd is never fd_install()ed.
RGXKickTA3D2 still returns success + ghost fd numbers, so userspace sees EBADF
fds and Mesa/Vulkan trips over broken waits (e.g. frame 2 VK_ERROR_DEVICE_LOST).

The fix is the two 64-bit LDR immediate-offset fields (imm12: 72/8=9 -> 88/8=11):

  pvr_sync_finalise_fence      +0x1c: f9402680  ldr x0,[x20,#72]  -> f9402e80 (#88)
  pvr_sync_rollback_fence_data +0x18: f9402422  ldr x2,[x1, #72]  -> f9402c22 (#88)

This script patches an on-disk .ko in place (after making a .bak). It refuses
to apply unless the expected original bytes are present.

Note: the module also needs its dependent vermagic/kallsyms relocation context
to load normally; for a live already-loaded module, the same two bytes can be
patched in the module .text in RAM (see the markdown note).
"""
import argparse, hashlib, pathlib, shutil, sys

PATCHES = [
    # (file_offset, original_bytes, patched_bytes, name)
    (0x92AF8, bytes.fromhex("802640f9"), bytes.fromhex("802e40f9"),
     "pvr_sync_finalise_fence: ldr x0,[x20,#72] -> [x20,#88]"),
    (0x92A20, bytes.fromhex("222440f9"), bytes.fromhex("222c40f9"),
     "pvr_sync_rollback_fence_data: ldr x2,[x1,#72] -> [x1,#88]"),
]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ko", help="path to pvrsrvkm.ko")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    p = pathlib.Path(args.ko)
    data = bytearray(p.read_bytes())
    for off, old, new, name in PATCHES:
        got = bytes(data[off:off+4])
        if got == new:
            print(f"ALREADY PATCHED: {name} @ {off:#x}")
            continue
        if got != old:
            print(f"MISMATCH: {name} @ {off:#x}: got {got.hex()} expected {old.hex()}", file=sys.stderr)
            return 2
        print(f"PATCH: {name} @ {off:#x} {old.hex()} -> {new.hex()}")
        data[off:off+4] = new
    if args.dry_run:
        print("dry-run: no changes written")
        return 0
    bak = p.with_suffix(p.suffix + ".bak")
    if not bak.exists():
        shutil.copy2(p, bak)
        print(f"backup: {bak}")
    p.write_bytes(data)
    print(f"wrote: {p}")
    print(f"sha256: {hashlib.sha256(data).hexdigest()}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
