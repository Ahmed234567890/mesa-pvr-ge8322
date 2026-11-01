# VA-API hardware decode (Phases 3–4)

A VA-API driver, `pvr_drv_video.so`, that translates H.264 and HEVC VLD into
the SPRD hardware decoders (`OMX.sprd.h264.decoder`, `OMX.sprd.hevc.decoder`)
through libhybris. It exists so that ordinary VA-API clients — FFmpeg, mpv,
Chromium, GStreamer through `vah264dec`/`vahevcdec` — decode video on the
GE8322 instead of the CPU, with no per-app workarounds.

```
 client (ffmpeg -hwaccel vaapi)
   |  libva
   v
 pvr_drv_video.so            <- this directory
   |  VAPictureParameterBufferH264/HEVC + the slice NALs
   |  -> synthesised parameter sets + slices, Annex B
   v
 omx-video-dec.c             <- wrapper: one NAL per buffer, pump thread
   |  libhybris
   v
 OMX.sprd.{h264,hevc}.decoder  <- vendor VSP decoder
```

## Status

| Item | Result |
| --- | --- |
| H.264 decode, 320x240 | bit-exact vs. FFmpeg |
| H.264 decode, 640x480, bf 0/1/2/3 | bit-exact vs. FFmpeg |
| H.264 decode, 1920x1080, bf 3 | bit-exact vs. FFmpeg |
| H.264 decode, 60 frames / 3 GOPs, bf 3 | bit-exact vs. FFmpeg |
| Mid-stream `PortSettingsChanged` | handled, stream stays bit-exact |
| HEVC decode, 320x240 and 640x480, bf 0/1/2/3 | bit-exact vs. FFmpeg |
| HEVC decode, 1280x720 and 1920x1080 | bit-exact vs. FFmpeg |
| HEVC decode, bf 4 and bf 5 | bit-exact vs. FFmpeg |
| HEVC decode, 60 frames / 3 GOPs | bit-exact vs. FFmpeg |
| HEVC, open-GOP and non-pyramid B | bit-exact vs. FFmpeg |
| HEVC mid-stream 320x240 → 640x480 | bit-exact vs. FFmpeg |
| VP9 | driver path implemented, untested end to end |
| MPEG-4 / H.263 | not reachable through VA-API (FFmpeg has no VA-API hwaccel for them) |
| AV1 | software only |
| `vaExportSurfaceHandle` | `VA_STATUS_ERROR_UNIMPLEMENTED` (no `/dev/dri`) |

Output is always copied to CPU memory. The desktop compositor path
(`vaPutSurface`) composites on the CPU; this stack has no DRM node to import
into, so zero-copy export is not available.

## Why this shape

**One NAL per input buffer, each starting with the Annex B start code.** The
vendor component rejects anything else; `pvd_submit()` splits an access unit
and tags every NAL with the same timestamp.

**Display order comes from the picture order count, not the timestamp.** The
component emits pictures in display order but echoes `nTimeStamp` as a counter
of its own, so a timestamp cannot identify a picture. Each pending access unit
carries a key `(generation << 32) | (poc + 1)` built from `CurrPic` in
`VAPictureParameterBufferH264` or `VAPictureParameterBufferHEVC`, and the pump
maps each emitted picture onto the smallest pending key above the last one
delivered. The generation is bumped when an access unit contains an IDR, because
an IDR restarts the count.

Because that mapping assumes the component emits in monotonic display order, the
HEVC decoder has to be told how far it may reorder — see
[HEVC reorder depth](#hevc-reorder-depth) below.

**The output port is settled before the first picture.** The component opens
with a 320x240 placeholder and announces `PortSettingsChanged` once it has
parsed a sequence header. `pvd_submit()` therefore hands it the parameter sets
alone on the first call, waits for the announcement, and lets the pump rebuild
the port while nothing is decoded. Without this the first access unit is
discarded by the teardown and has to be replayed, and the component re-emits
its in-flight picture after the rebuild, so one picture is duplicated and the
whole stream is off by one.

**The first `PortSettingsChanged` always rebuilds, later ones only if the
geometry moved.** The component announces it more than once; ignoring the first
one — even when the geometry already matches — leaves it waiting for the
client and it never produces a picture.

**A drained decoder is restarted, not reused.** A decoder with B-frames holds
the last few pictures until it is told the stream ended. `vaSyncSurface()`
gives the pictures 800 ms, and if nothing arrives while no new access unit has
been submitted it sends the end-of-stream marker and waits for the tail. Any
later `vaBeginPicture()` restarts the component and replays from the last IDR.
Only one end-of-stream marker is ever in flight: two racing flushes used to
queue the same buffer twice.

**The pump never waits while holding the decode lock.** It used to call
`pvd_dequeue(..., 100 ms)` inside the lock, which starved the flush and the
teardown for seconds — the end of every B-frame stream turned into a stall. It
now waits on the wrapper's own condition variable and takes the decode lock
only for the dequeue itself.

## HEVC reorder depth

HEVC hands the driver even less than H.264 does. `VAPictureParameterBufferHEVC`
and `VASliceParameterBufferHEVC` describe the picture and the slice header, but
there is no VPS, SPS or PPS anywhere in the VA-API buffers, so the driver builds
them from the parameter buffer: profile/level, chroma format, picture size, bit
depths, coding-block and transform-block sizes, SAO, PCM, temporal MVP, tiles,
deblocking and the QP offsets. Every field that affects decoding comes from
`VAPictureParameterBufferHEVC` verbatim.

The one value that cannot be copied is `sps_max_num_reorder_pics`. VA-API does
not carry it, and FFmpeg leaves `NoPicReorderingFlag` clear even for a stream
with no reordering at all, so it has to be inferred — and it matters, because
the vendor decoder takes it as the number of pictures to hold before it emits
anything:

* Declare too little and the decoder emits in decode order. The pump maps
  emissions onto surfaces by picture order count, which assumes monotonic
  display order, so the pictures it has already passed are never delivered and
  the client's `vaSyncSurface()` times out.
* Declare too much and the decoder holds pictures that never come. A client
  that knows the real stream and pipelines one picture at a time blocks on the
  first one, the 800 ms grace expires, the driver flushes, and the restart
  replays the last GOP — the first pictures are emitted twice and the tail is
  lost.

The value is therefore inferred from the picture order count. Within a GOP the
count rises by one per picture when nothing is reordered, and jumps when
pictures are decoded later than they are displayed; a jump of more than one, or
a count that goes backwards, means the stream reorders. An IDR restarts the
count and is not evidence either way. The driver declares `0` for a stream that
has shown no reordering and `2` once it has. Two covers every structure measured
on this decoder — 1 to 5 B-frames, 720p and 1080p, open-GOP and non-pyramid —
while three already breaks a stream with a single B-frame.

The SPS is repeated in front of every access unit, so the value settles on the
second picture of the stream and does not change again.

## Layout

| File | Purpose |
| --- | --- |
| `src/va-pvr.c` | the VA-API driver (vtable, surfaces, context, pump) |
| `src/omx-video-dec.c` | vendor decoder wrapper (buffers, replay, drain) |
| `src/omx-video-dec.h` | wrapper API |
| `src/pvd-probe.c` | wrapper test without VA-API (`--au` / `--nal`) |
| `src/va-probe.c` | `vainfo`-style probe; used by the verification matrix |
| `va-pvr-env` | environment wrapper (libhybris + `LIBVA_DRIVER_NAME=pvr`) |
| `build-vaapi.sh` | host side: push sources, build in the chroot, install |
| `phone/build-vaapi.sh` | phone side: the actual `gcc` invocations |

## Build and install

```sh
# host, with adb and root on the phone
SERIAL=<serial> video/build-vaapi.sh
```

This installs into the chroot:

```
/opt/pvr-bridge/video/lib/dri/pvr_drv_video.so
/opt/pvr-bridge/video/bin/{va-pvr-env,va-probe,pvd-probe}
```

The driver is built on the phone because it needs the chroot's `libva` headers
and the OMX headers staged by `encoders/build-omx-enc.sh`. Nothing is installed
into the Kali package database: the files live under `/opt/pvr-bridge` and the
driver is selected by `LIBVA_DRIVER_NAME=pvr` + `LIBVA_DRIVERS_PATH`, which
`va-pvr-env` sets.

## Use

```sh
# what the driver offers
/opt/pvr-bridge/video/bin/va-pvr-env /opt/pvr-bridge/video/bin/va-probe

# decode to raw NV12 and compare with the software decoder
/opt/pvr-bridge/video/bin/va-pvr-env \
  ffmpeg -nostdin -vaapi_device :1 -hwaccel vaapi -hwaccel_output_format vaapi \
         -i in.h264 -vf hwdownload,format=nv12 -f rawvideo -pix_fmt nv12 -y out.nv12

# the same for HEVC
/opt/pvr-bridge/video/bin/va-pvr-env \
  ffmpeg -nostdin -vaapi_device :1 -hwaccel vaapi -hwaccel_output_format vaapi \
         -i in.h265 -vf hwdownload,format=nv12 -f rawvideo -pix_fmt nv12 -y out.nv12
```

`DISPLAY` must name a live X server even though the driver never draws:
libva's X11 entry point needs it, and `-vaapi_device :1` fails with
`No VA display found for device :1` if Termux:X11 is down.

## Debugging

| Variable | Effect |
| --- | --- |
| `VA_PVR_DEBUG=1` | driver trace: submits, picture mapping, sync decisions |
| `PVD_DEBUG=1` | wrapper trace: events, buffers, reconfiguration, flush |
| `VA_PVR_DUMP=<dir>` | write each submitted access unit as Annex B (`.h264` / `.h265`) |
| `VA_PVR_DUMP_FRAMES=<dir>` | write each decoded picture as `f.<ts>.nv12` |
| `PVD_PRESIZE=1` | pre-size the output port at open (component then produces nothing; kept for experiments) |

## Known gaps

* **HEVC conformance window.** `VAPictureParameterBufferHEVC` carries no
  conformance window, so the SPS is written with none. A stream whose coded
  size differs from its display size decodes to the coded size; nothing in the
  VA-API buffers says where the crop is.
* **HEVC short-term reference picture sets.** When `num_short_term_ref_pic_sets`
  is not zero the driver cannot write them, because VA-API exposes the count but
  not the sets. It warns once and writes none. Streams that signal the sets
  explicitly in each slice header — what x265 produces — are unaffected.
* **HEVC non-uniform tiles** are assumed uniform: VA-API carries the tile counts
  but not the per-column and per-row widths.
* **VP9.** The driver passes the whole compressed frame (no start codes) and
  does not split it, which is what the component expects, but the chroot has no
  VP9 encoder to build a fixture with.
* **`pic_order_cnt_type == 1`** streams warn and fall back to a single
  zero-offset cycle; non-flat scaling matrices are not reconstructed.
* **`vaExportSurfaceHandle`** cannot be implemented without a DRM node.
