/*
 * omx-video-dec - small wrapper around the SPRD OpenMAX video decoders.
 *
 * This is the decode engine behind the VA-API driver in this directory.  It
 * is a distilled version of encoders/src/omx-dec.c: the same libhybris
 * bootstrap, the same two Android 14 patches, and the same port/buffer
 * sequence, but packaged as a library with an instance pointer instead of a
 * command-line tool with file globals.
 *
 * The API is deliberately small and asynchronous:
 *
 *   pvd_open()     create a decoder for one codec
 *   pvd_submit()   hand it one access unit (a complete compressed picture)
 *   pvd_dequeue()  collect a decoded picture, in display order
 *   pvd_release()  give the output buffer back so decoding can continue
 *   pvd_close()    tear the component down
 *
 * Output buffers are owned by the component ("allocate-on-output-ports"), so
 * the pixels stay valid until pvd_release() is called for that frame.
 */
#ifndef OMX_VIDEO_DEC_H
#define OMX_VIDEO_DEC_H

#include <stddef.h>
#include <stdint.h>

typedef struct Pvd Pvd;

enum pvd_codec {
    PVD_H264 = 0,
    PVD_HEVC,
    PVD_VP9,
    PVD_MPEG4,
    PVD_H263,
};

typedef struct {
    const uint8_t *data;   /* NV12, valid until pvd_release() */
    uint32_t len;
    uint64_t ts;           /* echoed back from pvd_submit() */
    /* Geometry of the decoder's output buffer. */
    int stride;
    int slice;
    /* Visible rectangle inside that buffer. */
    int crop_x, crop_y, crop_w, crop_h;
    void *priv;
} PvdFrame;

/*
 * Create a decoder.  width/height are the expected picture size and are only
 * used for logging: the component derives the real geometry from the stream.
 * Returns NULL on failure and fills err with a reason.
 */
Pvd *pvd_open(enum pvd_codec codec, int width, int height,
              char *err, size_t errlen);

/* Queue one access unit.  Returns 0 on success, -1 on failure. */
int pvd_submit(Pvd *d, const void *data, size_t len, uint64_t ts);

/*
 * Wait up to timeout_ms for the output queue to change, without holding the
 * caller's decode lock.  Lets a pump idle cheaply while a submit or a flush
 * that needs that lock can still get in.
 */
int pvd_wait(Pvd *d, int timeout_ms);

/*
 * Wait up to timeout_ms for a decoded picture.
 * Returns 1 and fills *out on success, 0 on timeout, -1 on decoder error.
 */
int pvd_dequeue(Pvd *d, PvdFrame *out, int timeout_ms);

/* Return the output buffer to the component. */
void pvd_release(Pvd *d, PvdFrame *f);

/*
 * Tell the component the stream has ended.
 *
 * A decoder with B-frames reorders: it holds pictures back until it can emit
 * them in display order, and the last few of a stream never come out at all
 * unless it is told there is nothing more.  This sends that marker.  The
 * component then drops its reference pictures, so pvd_restart() is required
 * before submitting anything else.
 */
int pvd_drain(Pvd *d);

/*
 * Prepare a drained decoder for more pictures by restarting it from the last
 * IDR.  Does nothing if the decoder was not drained.  Returns 0 on success.
 */
int pvd_restart(Pvd *d);

/* Tear the component down.  Safe to call with NULL. */
void pvd_close(Pvd *d);

/* Non-zero once the component reported an error event. */
int pvd_error(Pvd *d);

/* Human-readable name of the codec, for logging. */
const char *pvd_codec_name(enum pvd_codec codec);

#endif
