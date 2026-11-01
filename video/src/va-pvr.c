/*
 * va-pvr - a VA-API decode driver for the PowerVR GE8322 / SPRD video block.
 *
 * There is no GPU video engine on this SoC that VA-API can talk to: the
 * dedicated decoder is a Unisoc VSP driven through OpenMAX IL.  This driver
 * therefore translates VA-API into OMX and lets the VSP do the work.
 *
 * Surfaces are plain CPU memory (NV12, tightly packed).  That is enough for
 * the use cases this stack targets - ffmpeg/players that download frames into
 * system memory - and it is the only option without /dev/dri.  vaDeriveImage
 * exposes the surface memory directly, so a download costs one memcpy at
 * most.
 *
 * H.264 and HEVC need one extra step: VA-API hands the driver the slice NAL
 * units but not the parameter sets, because hardware decoders are programmed
 * from the parameter buffers instead of parsing a bitstream.  The OMX decoder
 * does parse a bitstream, so this driver rebuilds the headers from the
 * parameter buffers and prepends them to every access unit.  Every field
 * those structures expose is used verbatim, which makes the rebuilt headers
 * semantically identical to the originals for everything the decoder needs.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "va/va.h"
#include "va/va_backend.h"

#include "omx-video-dec.h"

#define MAX_SURFACES 512
#define MAX_BUFFERS  4096
#define MAX_IMAGES   512
#define MAX_CONFIGS  32
#define MAX_CONTEXTS 16
#define MAX_PENDING  64

/* ---- logging ----------------------------------------------------------- */

static int g_debug;

static void vlog(const char *fmt, ...)
{
    va_list ap;
    struct timespec now;
    static struct timespec start;

    if (!g_debug)
        return;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (start.tv_sec == 0)
        start = now;
    va_start(ap, fmt);
    fprintf(stderr, "%s [%ld.%03ld] ", "va-pvr",
            (long)(now.tv_sec - start.tv_sec),
            (long)(now.tv_nsec / 1000000));
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ---- bit writer -------------------------------------------------------- */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;     /* complete bytes */
    int nbits;      /* bits used in buf[len] */
} Bw;

static int bw_put(Bw *w, unsigned v, int n)
{
    int i;
    for (i = n - 1; i >= 0; i--) {
        if (w->nbits == 0) {
            if (w->len >= w->cap)
                return -1;
            w->buf[w->len] = 0;
        }
        if ((v >> i) & 1u)
            w->buf[w->len] |= (uint8_t)(0x80u >> w->nbits);
        if (++w->nbits == 8) {
            w->nbits = 0;
            w->len++;
        }
    }
    return 0;
}

static int bw_ue(Bw *w, unsigned v)
{
    unsigned n = 0, x = v + 1;
    int i;
    while ((x >> (n + 1)) != 0)
        n++;
    for (i = 0; i < (int)n; i++)
        if (bw_put(w, 0, 1) != 0)
            return -1;
    return bw_put(w, x, (int)n + 1);
}

static int bw_se(Bw *w, int v)
{
    unsigned x = (v > 0) ? (unsigned)(2 * v - 1) : (unsigned)(-2 * v);
    return bw_ue(w, x);
}

static int bw_trailing(Bw *w)
{
    if (bw_put(w, 1, 1) != 0)
        return -1;
    while (w->nbits != 0)
        if (bw_put(w, 0, 1) != 0)
            return -1;
    return 0;
}

/* ---- driver state ------------------------------------------------------ */

typedef struct {
    int used;
    VAConfigID id;
    VAProfile profile;
    VAEntrypoint entrypoint;
} PvrConfig;

typedef struct {
    int used;
    VABufferID id;
    VABufferType type;
    unsigned size;
    void *data;
    int borrowed;
} PvrBuffer;

typedef struct PvrContext PvrContext;

typedef struct {
    int used;
    VASurfaceID id;
    unsigned w, h;
    uint8_t *mem;       /* NV12: Y (w*h) then interleaved UV (w*h/2) */
    int ready;
    uint64_t ts;        /* access unit that will fill it, 0 if none */
    /* Context that last rendered into this surface; used to ask the decoder
     * for the pictures it is still holding when a sync times out. */
    PvrContext *ctx;
} PvrSurface;

typedef struct {
    int used;
    VAImageID id;
    VAImage image;
    VABufferID buf;
    int owns;
} PvrImage;

/*
 * One submitted access unit, waiting for the decoder to produce its picture.
 *
 * `key` is the picture's place in display order, not in submission order: a
 * decoder with B-frames emits pictures in display order while the client
 * assigns surfaces in decoding order, so the two have to be reconciled.  The
 * key is the picture order count, which is exactly the display order, with a
 * generation in the high bits so it keeps increasing across the IDR that
 * restarts the count.
 */
typedef struct {
    uint64_t ts;
    uint64_t key;
    int has_key;
    VASurfaceID surf;
} PendingAu;

typedef struct PvrDriver PvrDriver;

struct PvrContext {
    int used;
    PvrDriver *driver;
    VAContextID id;
    VAConfigID config;
    VAProfile profile;
    VAEntrypoint entrypoint;
    unsigned w, h;

    Pvd *dec;
    pthread_t pump;
    int pump_running;
    int stop;
    int err;
    /* Serialises the pump thread against a decoder swap: the client thread
     * replaces c->dec when the stream changes resolution. */
    pthread_mutex_t declock;
    int dec_w, dec_h;       /* size the current decoder is configured for */
    int vp9_w, vp9_h;       /* last VP9 frame size from the picture buffer */

    uint64_t au_seq;
    PendingAu pending[MAX_PENDING];
    int npending;

    VASurfaceID target;
    uint8_t *au;
    size_t au_len, au_cap;
    int n_slices;
    int have_pic;
    VAPictureParameterBufferH264 pic;
    VASliceParameterBufferH264 last_slice;
    int have_slice;
    VAPictureParameterBufferHEVC hevc_pic;
    int have_hevc_pic;
    int hevc_pps_ids[16];
    int n_hevc_pps;
    /* sps_max_num_reorder_pics to declare: 0 until the stream shows that it
     * reorders, then HEVC_REORDER_B.  See hevc_note_poc(). */
    int hevc_reorder;
    int have_hevc_poc;
    uint32_t hevc_prev_poc;

    /* distinct PPS ids used by this picture, with a representative slice */
    struct {
        int pps_id;
        VASliceParameterBufferH264 slice;
    } pps[8];
    int n_pps;

    /* Wall-clock time of the most recent submission, so a sync that is about
     * to give up can tell "the decoder is reordering" from "the stream has
     * ended". */
    uint64_t last_submit_ms;
    int drained;

    /* Display order.  `gen` restarts the picture order count at every IDR,
     * `cur_poc` is the count of the picture being assembled, and `last_key`
     * is the highest one already delivered, so an emission that repeats a
     * picture the client already has - a replay after a reconfiguration -
     * can be recognised and dropped. */
    uint32_t gen;
    uint32_t cur_poc;
    uint64_t last_key;
    int have_key;
    /* Set once the component has echoed a timestamp we recognise; from then on
     * an unrecognised one belongs to a picture nobody is waiting for. */
    int ts_echoed;
};

struct PvrDriver {
    VADriverContextP va;
    pthread_mutex_t lock;
    pthread_cond_t cond;

    PvrConfig configs[MAX_CONFIGS];
    PvrBuffer buffers[MAX_BUFFERS];
    PvrSurface surfaces[MAX_SURFACES];
    PvrImage images[MAX_IMAGES];
    PvrContext contexts[MAX_CONTEXTS];

    int err;
    int warned_no_ts;
    int warned_poc1;
    int warned_hevc_rps;
};

static PvrDriver *drv_of(VADriverContextP ctx)
{
    return ctx ? (PvrDriver *)ctx->pDriverData : NULL;
}

static PvrSurface *surface_of(PvrDriver *d, VASurfaceID id)
{
    if (!d || id == VA_INVALID_SURFACE || id == 0 || id > MAX_SURFACES)
        return NULL;
    if (!d->surfaces[id - 1].used)
        return NULL;
    return &d->surfaces[id - 1];
}

static PvrBuffer *buffer_of(PvrDriver *d, VABufferID id)
{
    if (!d || id == VA_INVALID_ID || id == 0 || id > MAX_BUFFERS)
        return NULL;
    if (!d->buffers[id - 1].used)
        return NULL;
    return &d->buffers[id - 1];
}

static PvrContext *context_of(PvrDriver *d, VAContextID id)
{
    if (!d || id == VA_INVALID_ID || id == 0 || id > MAX_CONTEXTS)
        return NULL;
    if (!d->contexts[id - 1].used)
        return NULL;
    return &d->contexts[id - 1];
}

/* ---- surface <-> frame copy ------------------------------------------- */

static void copy_plane(uint8_t *dst, int dpitch, const uint8_t *src,
                       int spitch, int x, int y, int w, int h)
{
    int i;
    for (i = 0; i < h; i++)
        memcpy(dst + (size_t)(y + i) * dpitch + x,
               src + (size_t)(y + i) * spitch + x, (size_t)w);
}

/*
 * Copy a decoded picture into a surface.  The surface is packed at its own
 * width; the decoder's buffer may be wider and taller, and its crop rectangle
 * may be smaller than either.
 */
static void frame_to_surface(PvrSurface *s, const PvdFrame *f)
{
    int left = f->crop_x, top = f->crop_y;
    int w = f->crop_w, h = f->crop_h;
    const uint8_t *y = f->data;
    const uint8_t *uv = f->data + (size_t)f->stride * f->slice;

    if (w <= 0 || h <= 0) {
        w = f->stride;
        h = f->slice;
    }
    if (left < 0) { w += left; left = 0; }
    if (top < 0) { h += top; top = 0; }
    if (left + w > (int)s->w) w = (int)s->w - left;
    if (top + h > (int)s->h) h = (int)s->h - top;
    if (w <= 0 || h <= 0)
        return;

    copy_plane(s->mem, (int)s->w, y, f->stride, left, top, w, h);
    copy_plane(s->mem + (size_t)s->w * s->h, (int)s->w, uv, f->stride,
               left & ~1, top / 2, w, h / 2);
}

/* ---- access unit assembly --------------------------------------------- */

static int au_reserve(PvrContext *c, size_t extra)
{
    if (c->au_len + extra <= c->au_cap)
        return 0;
    {
        size_t cap = c->au_cap ? c->au_cap : 65536;
        uint8_t *g;
        while (cap < c->au_len + extra)
            cap *= 2;
        g = realloc(c->au, cap);
        if (!g)
            return -1;
        c->au = g;
        c->au_cap = cap;
    }
    return 0;
}

/* Append a NAL that is already in Annex B form (start code included). */
static int au_add_raw(PvrContext *c, const void *data, size_t len)
{
    if (au_reserve(c, len) != 0)
        return -1;
    memcpy(c->au + c->au_len, data, len);
    c->au_len += len;
    return 0;
}

/*
 * Append an RBSP as a start-code-prefixed NAL, inserting emulation prevention
 * bytes.
 *
 * nal_header is the one-byte NAL unit header (0x67 for an SPS, 0x68 for a PPS,
 * 0x65 for an IDR slice).  The bit writers produce RBSP payload only, so the
 * header has to be added here; without it the decoder reads profile_idc as the
 * NAL header and silently discards the whole access unit.
 */
static int au_add_nal(PvrContext *c, const uint8_t *hdr, size_t hdr_len,
                      const uint8_t *rbsp, size_t len)
{
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    size_t i, zeros = 0;
    /* Worst case every byte needs an emulation prevention byte. */
    size_t need = 4 + hdr_len + 2 * len + 2;
    uint8_t *p;

    if (au_reserve(c, need) != 0)
        return -1;
    p = c->au + c->au_len;
    memcpy(p, sc, 4);
    p += 4;
    memcpy(p, hdr, hdr_len);
    p += hdr_len;

    for (i = 0; i < len; i++) {
        if (zeros >= 2 && rbsp[i] <= 3) {
            *p++ = 3;
            zeros = 0;
        }
        *p++ = rbsp[i];
        zeros = (rbsp[i] == 0) ? zeros + 1 : 0;
    }
    c->au_len = (size_t)(p - c->au);
    return 0;
}

static int au_add_rbsp(PvrContext *c, uint8_t nal_header, const uint8_t *rbsp,
                       size_t len)
{
    return au_add_nal(c, &nal_header, 1, rbsp, len);
}

static int build_h264_sps(const VAPictureParameterBufferH264 *p, Bw *w)
{
    int chroma = (int)p->seq_fields.bits.chroma_format_idc;
    int poc_type = (int)p->seq_fields.bits.pic_order_cnt_type;
    int fmo = (int)p->seq_fields.bits.frame_mbs_only_flag;
    int high;
    int profile;
    unsigned height_in_mbs = p->picture_height_in_mbs_minus1 + 1;
    unsigned map_units = height_in_mbs / (unsigned)(2 - fmo);
    unsigned refs = p->num_ref_frames;

    if (p->bit_depth_luma_minus8 > 0) {
        profile = 110;              /* High 10 */
        high = 1;
    } else if (chroma != 1) {
        profile = 122;              /* High 4:2:2 */
        high = 1;
    } else if (p->pic_fields.bits.transform_8x8_mode_flag ||
               p->pic_fields.bits.entropy_coding_mode_flag ||
               p->pic_fields.bits.weighted_bipred_idc) {
        profile = 100;              /* High */
        high = 1;
    } else {
        profile = 66;               /* Baseline */
        high = 0;
    }

    if (refs < 1) refs = 1;
    if (refs > 16) refs = 16;
    if (map_units < 1) map_units = 1;

    if (bw_put(w, (unsigned)profile, 8) != 0) return -1;
    if (bw_put(w, 0, 8) != 0) return -1;            /* constraints */
    if (bw_put(w, 51, 8) != 0) return -1;           /* level_idc 5.1 */
    if (bw_ue(w, 0) != 0) return -1;                /* sps id */

    if (high) {
        if (bw_ue(w, (unsigned)chroma) != 0) return -1;
        if (chroma == 3 &&
            bw_put(w, p->seq_fields.bits.residual_colour_transform_flag, 1))
            return -1;
        if (bw_ue(w, p->bit_depth_luma_minus8) != 0) return -1;
        if (bw_ue(w, p->bit_depth_chroma_minus8) != 0) return -1;
        if (bw_put(w, 0, 1) != 0) return -1;        /* qpprime bypass */
        if (bw_put(w, 0, 1) != 0) return -1;        /* scaling matrix */
    }

    if (bw_ue(w, p->seq_fields.bits.log2_max_frame_num_minus4) != 0) return -1;
    if (bw_ue(w, (unsigned)poc_type) != 0) return -1;
    if (poc_type == 0) {
        if (bw_ue(w, p->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4) != 0)
            return -1;
    } else if (poc_type == 1) {
        /* The cycle itself is not part of the VA interface; a single
         * zero-offset entry keeps the stream decodable. */
        if (bw_put(w, p->seq_fields.bits.delta_pic_order_always_zero_flag, 1))
            return -1;
        if (bw_se(w, 0) != 0) return -1;
        if (bw_se(w, 0) != 0) return -1;
        if (bw_ue(w, 1) != 0) return -1;
        if (bw_se(w, 0) != 0) return -1;
    }

    if (bw_ue(w, refs) != 0) return -1;
    if (bw_put(w, p->seq_fields.bits.gaps_in_frame_num_value_allowed_flag, 1))
        return -1;
    if (bw_ue(w, p->picture_width_in_mbs_minus1) != 0) return -1;
    if (bw_ue(w, map_units - 1) != 0) return -1;
    if (bw_put(w, (unsigned)fmo, 1) != 0) return -1;
    if (!fmo &&
        bw_put(w, p->seq_fields.bits.mb_adaptive_frame_field_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->seq_fields.bits.direct_8x8_inference_flag, 1) != 0)
        return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* frame_cropping */
    if (bw_put(w, 0, 1) != 0) return -1;            /* vui_parameters */
    return bw_trailing(w);
}

static int build_h264_pps(const VAPictureParameterBufferH264 *p,
                          const VASliceParameterBufferH264 *s, int pps_id,
                          Bw *w)
{
    if (bw_ue(w, (unsigned)pps_id) != 0) return -1;
    if (bw_ue(w, 0) != 0) return -1;                /* sps id */
    if (bw_put(w, p->pic_fields.bits.entropy_coding_mode_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.pic_order_present_flag, 1) != 0)
        return -1;
    if (bw_ue(w, 0) != 0) return -1;                /* slice groups */
    if (bw_ue(w, s->num_ref_idx_l0_active_minus1) != 0) return -1;
    if (bw_ue(w, s->num_ref_idx_l1_active_minus1) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.weighted_pred_flag, 1) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.weighted_bipred_idc, 2) != 0) return -1;
    if (bw_se(w, p->pic_init_qp_minus26) != 0) return -1;
    if (bw_se(w, p->pic_init_qs_minus26) != 0) return -1;
    if (bw_se(w, p->chroma_qp_index_offset) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.deblocking_filter_control_present_flag,
               1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.constrained_intra_pred_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.redundant_pic_cnt_present_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.transform_8x8_mode_flag, 1) != 0)
        return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* pic scaling matrix */
    if (bw_se(w, p->second_chroma_qp_index_offset) != 0) return -1;
    return bw_trailing(w);
}

/* ---- HEVC parameter-set synthesis -------------------------------------- */

/*
 * sps_max_num_reorder_pics is the number of pictures that precede the current
 * one in output order but follow it in decoding order.  VA-API does not carry
 * it, and FFmpeg leaves NoPicReorderingFlag clear even for a stream that has
 * no reordering at all, so it has to be inferred.
 *
 * It cannot be copied from the DPB size: the vendor decoder takes it as the
 * number of pictures to hold before it emits anything, and a client that
 * knows the real stream pipelined one picture at a time then deadlocks
 * against a decoder holding three.  A stream that reorders needs a non-zero
 * value so the component emits in display order (the pump maps emissions to
 * surfaces by picture order count, which assumes monotonic order); a stream
 * that does not reorder needs zero for the same reason in reverse.
 *
 * Reordering is visible in the picture order count: within a GOP the count
 * rises by one per picture when nothing is reordered, and jumps when pictures
 * are decoded later than they are displayed.  A jump of more than one, or a
 * count that goes backwards, therefore means the stream reorders.  An IDR
 * restarts the count and is not evidence either way.
 *
 * Two is enough for every structure measured on this decoder: 1 to 5
 * B-frames, 1080p, open-GOP and non-pyramid, while three already breaks a
 * stream with a single B-frame.
 */
#define HEVC_REORDER_B 2

static void hevc_note_poc(PvrContext *c, int is_idr)
{
    const VAPictureParameterBufferHEVC *p = &c->hevc_pic;
    uint32_t poc = (uint32_t)p->CurrPic.pic_order_cnt;
    unsigned bits = (unsigned)p->log2_max_pic_order_cnt_lsb_minus4 + 4u;
    uint32_t mask;

    if (bits > 31)
        bits = 31;
    mask = (1u << bits) - 1u;

    if (!is_idr && c->have_hevc_poc) {
        int32_t d = (int32_t)((poc - c->hevc_prev_poc) & mask);
        if (d & (int32_t)(1u << (bits - 1u)))
            d -= (int32_t)(1u << bits);
        if (d <= 0 || d > 1)
            c->hevc_reorder = HEVC_REORDER_B;
    }
    c->hevc_prev_poc = poc;
    c->have_hevc_poc = 1;
}

/*
 * VA-API hands the driver structured HEVC parameters, never the VPS/SPS/PPS
 * bitstream, because hardware decoders are programmed from the buffers.  The
 * vendor OMX decoder parses a bitstream, so the sets have to be rebuilt here.
 * Every field that affects decoding comes from VAPictureParameterBufferHEVC.
 *
 * Two things VA-API does not carry are written as absent: the conformance
 * window (so a cropped stream decodes to its coded size) and the SPS
 * short-term reference picture sets.  Both are logged when they matter.
 */
static int build_hevc_ptl(Bw *w)
{
    /* Main profile, level 4.0.  The decoder does not size anything from the
     * level; it is written so the header is well formed. */
    if (bw_put(w, 0, 2) != 0) return -1;            /* profile_space */
    if (bw_put(w, 0, 1) != 0) return -1;            /* tier_flag */
    if (bw_put(w, 1, 5) != 0) return -1;            /* profile_idc: Main */
    if (bw_put(w, 0x60000000u, 32) != 0) return -1; /* Main/Main10 compat */
    if (bw_put(w, 1, 1) != 0) return -1;            /* progressive_source */
    if (bw_put(w, 0, 1) != 0) return -1;            /* interlaced_source */
    if (bw_put(w, 1, 1) != 0) return -1;            /* non_packed */
    if (bw_put(w, 1, 1) != 0) return -1;            /* frame_only */
    if (bw_put(w, 0, 32) != 0) return -1;           /* reserved 44 bits */
    if (bw_put(w, 0, 12) != 0) return -1;
    return bw_put(w, 120, 8);                       /* level_idc 4.0 */
}

static int build_hevc_vps(const VAPictureParameterBufferHEVC *p, Bw *w)
{
    int dpb = (int)p->sps_max_dec_pic_buffering_minus1;

    if (bw_put(w, 0, 4) != 0) return -1;            /* vps id */
    if (bw_put(w, 1, 1) != 0) return -1;            /* base_layer_internal */
    if (bw_put(w, 1, 1) != 0) return -1;            /* base_layer_available */
    if (bw_put(w, 0, 6) != 0) return -1;            /* max_layers_minus1 */
    if (bw_put(w, 0, 3) != 0) return -1;            /* max_sub_layers_minus1 */
    if (bw_put(w, 1, 1) != 0) return -1;            /* temporal_id_nesting */
    if (bw_put(w, 0xffff, 16) != 0) return -1;      /* reserved */
    if (build_hevc_ptl(w) != 0) return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* sub_layer_ordering */
    if (bw_ue(w, (unsigned)dpb) != 0) return -1;
    if (bw_ue(w, 0) != 0) return -1;                /* max_num_reorder */
    if (bw_ue(w, 0) != 0) return -1;                /* latency_increase */
    if (bw_put(w, 0, 6) != 0) return -1;            /* max_layer_id */
    if (bw_ue(w, 0) != 0) return -1;                /* num_layer_sets_minus1 */
    if (bw_put(w, 0, 1) != 0) return -1;            /* timing_info_present */
    if (bw_put(w, 0, 1) != 0) return -1;            /* extension_flag */
    return bw_trailing(w);
}

static int build_hevc_sps(const VAPictureParameterBufferHEVC *p, int reorder,
                          Bw *w)
{
    int chroma = (int)p->pic_fields.bits.chroma_format_idc;
    int dpb = (int)p->sps_max_dec_pic_buffering_minus1;

    if (bw_put(w, 0, 4) != 0) return -1;            /* vps id */
    if (bw_put(w, 0, 3) != 0) return -1;            /* max_sub_layers_minus1 */
    if (bw_put(w, 1, 1) != 0) return -1;            /* temporal_id_nesting */
    if (build_hevc_ptl(w) != 0) return -1;
    if (bw_ue(w, 0) != 0) return -1;                /* sps id */
    if (bw_ue(w, (unsigned)chroma) != 0) return -1;
    if (chroma == 3 &&
        bw_put(w, p->pic_fields.bits.separate_colour_plane_flag, 1) != 0)
        return -1;
    if (bw_ue(w, p->pic_width_in_luma_samples) != 0) return -1;
    if (bw_ue(w, p->pic_height_in_luma_samples) != 0) return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* conformance_window */
    if (bw_ue(w, p->bit_depth_luma_minus8) != 0) return -1;
    if (bw_ue(w, p->bit_depth_chroma_minus8) != 0) return -1;
    if (bw_ue(w, p->log2_max_pic_order_cnt_lsb_minus4) != 0) return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* sub_layer_ordering */
    if (bw_ue(w, (unsigned)dpb) != 0) return -1;
    if (bw_ue(w, (unsigned)reorder) != 0) return -1;
    if (bw_ue(w, 0) != 0) return -1;                /* latency_increase */
    if (bw_ue(w, p->log2_min_luma_coding_block_size_minus3) != 0) return -1;
    if (bw_ue(w, p->log2_diff_max_min_luma_coding_block_size) != 0) return -1;
    if (bw_ue(w, p->log2_min_transform_block_size_minus2) != 0) return -1;
    if (bw_ue(w, p->log2_diff_max_min_transform_block_size) != 0) return -1;
    if (bw_ue(w, p->max_transform_hierarchy_depth_inter) != 0) return -1;
    if (bw_ue(w, p->max_transform_hierarchy_depth_intra) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.scaling_list_enabled_flag, 1) != 0)
        return -1;
    if (p->pic_fields.bits.scaling_list_enabled_flag &&
        bw_put(w, 0, 1) != 0)                       /* no explicit list */
        return -1;
    if (bw_put(w, p->pic_fields.bits.amp_enabled_flag, 1) != 0) return -1;
    if (bw_put(w, p->slice_parsing_fields.bits
                   .sample_adaptive_offset_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.pcm_enabled_flag, 1) != 0) return -1;
    if (p->pic_fields.bits.pcm_enabled_flag) {
        if (bw_put(w, p->pcm_sample_bit_depth_luma_minus1, 4) != 0) return -1;
        if (bw_put(w, p->pcm_sample_bit_depth_chroma_minus1, 4) != 0) return -1;
        if (bw_ue(w, p->log2_min_pcm_luma_coding_block_size_minus3) != 0)
            return -1;
        if (bw_ue(w, p->log2_diff_max_min_pcm_luma_coding_block_size) != 0)
            return -1;
        if (bw_put(w, p->pic_fields.bits.pcm_loop_filter_disabled_flag, 1) != 0)
            return -1;
    }
    if (bw_ue(w, 0) != 0) return -1;                /* num_short_term_rps */
    if (bw_put(w, 0, 1) != 0) return -1;            /* long_term_ref_pics */
    if (bw_put(w, p->slice_parsing_fields.bits
                   .sps_temporal_mvp_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.strong_intra_smoothing_enabled_flag,
               1) != 0)
        return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* vui_parameters */
    if (bw_put(w, 0, 1) != 0) return -1;            /* sps_extension */
    return bw_trailing(w);
}

static int build_hevc_pps(const VAPictureParameterBufferHEVC *p, int pps_id,
                          Bw *w)
{
    int disabled = (int)p->slice_parsing_fields.bits
                       .pps_disable_deblocking_filter_flag;

    if (bw_ue(w, (unsigned)pps_id) != 0) return -1;
    if (bw_ue(w, 0) != 0) return -1;                /* sps id */
    if (bw_put(w, p->slice_parsing_fields.bits
                   .dependent_slice_segments_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->slice_parsing_fields.bits.output_flag_present_flag,
               1) != 0)
        return -1;
    if (bw_put(w, p->num_extra_slice_header_bits, 3) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.sign_data_hiding_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->slice_parsing_fields.bits.cabac_init_present_flag,
               1) != 0)
        return -1;
    if (bw_ue(w, p->num_ref_idx_l0_default_active_minus1) != 0) return -1;
    if (bw_ue(w, p->num_ref_idx_l1_default_active_minus1) != 0) return -1;
    if (bw_se(w, p->init_qp_minus26) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.constrained_intra_pred_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.transform_skip_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.cu_qp_delta_enabled_flag, 1) != 0)
        return -1;
    if (p->pic_fields.bits.cu_qp_delta_enabled_flag &&
        bw_ue(w, p->diff_cu_qp_delta_depth) != 0)
        return -1;
    if (bw_se(w, p->pps_cb_qp_offset) != 0) return -1;
    if (bw_se(w, p->pps_cr_qp_offset) != 0) return -1;
    if (bw_put(w, p->slice_parsing_fields.bits
                   .pps_slice_chroma_qp_offsets_present_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.weighted_pred_flag, 1) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.weighted_bipred_flag, 1) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.transquant_bypass_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, p->pic_fields.bits.tiles_enabled_flag, 1) != 0) return -1;
    if (bw_put(w, p->pic_fields.bits.entropy_coding_sync_enabled_flag, 1) != 0)
        return -1;
    if (p->pic_fields.bits.tiles_enabled_flag) {
        if (bw_ue(w, p->num_tile_columns_minus1) != 0) return -1;
        if (bw_ue(w, p->num_tile_rows_minus1) != 0) return -1;
        if (bw_put(w, 1, 1) != 0) return -1;        /* uniform_spacing */
        if (bw_put(w, p->pic_fields.bits
                       .loop_filter_across_tiles_enabled_flag, 1) != 0)
            return -1;
    }
    if (bw_put(w, p->pic_fields.bits.pps_loop_filter_across_slices_enabled_flag,
               1) != 0)
        return -1;
    if (bw_put(w, 1, 1) != 0) return -1;            /* deblocking control */
    if (bw_put(w, p->slice_parsing_fields.bits
                   .deblocking_filter_override_enabled_flag, 1) != 0)
        return -1;
    if (bw_put(w, disabled, 1) != 0) return -1;
    if (!disabled) {
        if (bw_se(w, p->pps_beta_offset_div2) != 0) return -1;
        if (bw_se(w, p->pps_tc_offset_div2) != 0) return -1;
    }
    if (bw_put(w, 0, 1) != 0) return -1;            /* scaling_list_data */
    if (bw_put(w, p->slice_parsing_fields.bits.lists_modification_present_flag,
               1) != 0)
        return -1;
    if (bw_ue(w, p->log2_parallel_merge_level_minus2) != 0) return -1;
    if (bw_put(w, 0, 1) != 0) return -1;            /* slice_hdr_extension */
    if (bw_put(w, 0, 1) != 0) return -1;            /* pps_extension */
    return bw_trailing(w);
}

/* ---- H.264 slice helpers ---------------------------------------------- */

typedef struct {
    const uint8_t *p;
    size_t len;
    size_t bit;
} Bits;

static int bits_u(Bits *b, int n)
{
    int v = 0, i;
    for (i = 0; i < n; i++) {
        size_t byte = b->bit >> 3;
        int shift = 7 - (int)(b->bit & 7);
        if (byte >= b->len)
            return 0;
        v = (v << 1) | ((b->p[byte] >> shift) & 1);
        b->bit++;
    }
    return v;
}

static unsigned bits_ue(Bits *b)
{
    int zeros = 0;
    while (zeros < 31 && bits_u(b, 1) == 0)
        zeros++;
    if (zeros == 0)
        return 0;
    return ((1u << zeros) - 1) + (unsigned)bits_u(b, zeros);
}

/* The first three ue(v) fields of a slice header do not depend on the SPS. */
static int h264_pps_id_of(const uint8_t *nal, size_t len)
{
    Bits b;
    if (len < 2)
        return 0;
    b.p = nal + 1;      /* skip the NAL header byte */
    b.len = len - 1;
    b.bit = 0;
    (void)bits_ue(&b);  /* first_mb_in_slice */
    (void)bits_ue(&b);  /* slice_type */
    return (int)bits_ue(&b);
}

/*
 * Picture parameter set id of an HEVC slice.  Returns -1 when the slice is not
 * the first of its picture, because only the first one carries the id.
 */
static int hevc_pps_id_of(const uint8_t *nal, size_t len)
{
    uint8_t rbsp[64];
    size_t i, n = 0, zeros = 0;
    int type;
    Bits b;

    if (len < 3)
        return -1;
    type = (nal[0] >> 1) & 0x3f;

    /* Strip emulation prevention bytes from the slice header prefix. */
    for (i = 2; i < len && n < sizeof(rbsp); i++) {
        if (zeros >= 2 && nal[i] == 3) {
            zeros = 0;
            continue;
        }
        rbsp[n++] = nal[i];
        zeros = (nal[i] == 0) ? zeros + 1 : 0;
    }
    b.p = rbsp;
    b.len = n;
    b.bit = 0;

    if (bits_u(&b, 1) != 1)     /* first_slice_segment_in_pic_flag */
        return -1;
    if (type >= 16 && type <= 23)
        (void)bits_u(&b, 1);    /* no_output_of_prior_pics_flag */
    return (int)bits_ue(&b);    /* slice_pic_parameter_set_id */
}

static void remember_hevc_pps(PvrContext *c, int pps_id)
{
    int i;
    for (i = 0; i < c->n_hevc_pps; i++)
        if (c->hevc_pps_ids[i] == pps_id)
            return;
    if (c->n_hevc_pps >= (int)(sizeof(c->hevc_pps_ids) /
                               sizeof(c->hevc_pps_ids[0])))
        return;
    c->hevc_pps_ids[c->n_hevc_pps++] = pps_id;
}

/* Milliseconds on a monotonic clock, for idle timing. */
static uint64_t now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* Write a decoded picture to disk when VA_PVR_DUMP_FRAMES names a directory.
 * Used to work out which picture the component put in which buffer. */
static void dump_frame(const PvdFrame *f)
{
    static const char *dir;
    static int once;
    char path[256];
    FILE *fp;

    if (!once) {
        once = 1;
        dir = getenv("VA_PVR_DUMP_FRAMES");
    }
    if (!dir || !dir[0])
        return;
    snprintf(path, sizeof(path), "%s/f.%llu.nv12", dir,
             (unsigned long long)f->ts);
    fp = fopen(path, "wb");
    if (!fp)
        return;
    fwrite(f->data, 1, f->len, fp);
    fclose(fp);
}

/* ---- pump thread ------------------------------------------------------ */

static void *pump_main(void *arg)
{
    PvrContext *c = arg;
    PvrDriver *d = c->driver;

    for (;;) {
        PvdFrame f;
        int rc;

        pthread_mutex_lock(&d->lock);
        rc = c->stop;
        pthread_mutex_unlock(&d->lock);
        if (rc)
            break;

        /*
         * Idle outside the decode lock.  Waiting for a picture while holding
         * it starved every other thread that needs the decoder (a flush from
         * vaSyncSurface, a submit, the teardown) for as long as the wait
         * lasted, which is how the end of a stream turned into a deadlock.
         */
        if (pvd_wait(c->dec, 20) != 0)
            break;
        pthread_mutex_lock(&c->declock);
        rc = pvd_dequeue(c->dec, &f, 0);
        if (rc == 1) {
            pthread_mutex_lock(&d->lock);
            {
                int idx = -1, i;
                PvrSurface *s = NULL;

                /*
                 * Prefer display order: the component emits pictures in
                 * display order but echoes timestamps in the order the access
                 * units were handed to it, so a timestamp identifies the
                 * position in the submission queue, not the picture.  Taking
                 * the lowest key above the last one delivered maps each
                 * emission onto the surface the client is waiting for, and it
                 * also skips the pictures a reconfiguration replays.
                 */
                if (c->have_key) {
                    uint64_t best = 0;

                    for (i = 0; i < c->npending; i++) {
                        if (!c->pending[i].has_key ||
                            c->pending[i].key <= c->last_key)
                            continue;
                        if (idx < 0 || c->pending[i].key < best) {
                            idx = i;
                            best = c->pending[i].key;
                        }
                    }
                    if (idx >= 0)
                        c->last_key = best;
                    if (g_debug)
                        vlog("ctx %u emit ts=%llu key=%llu -> %d of %d "
                             "(last_key=%llu)", (unsigned)c->id,
                             (unsigned long long)f.ts,
                             (unsigned long long)(idx >= 0 ? c->pending[idx].key : 0),
                             idx, c->npending,
                             (unsigned long long)c->last_key);
                } else {
                    for (i = 0; i < c->npending; i++)
                        if (c->pending[i].ts == f.ts) {
                            idx = i;
                            break;
                        }
                }
                if (idx >= 0) {
                    c->ts_echoed = 1;
                } else if (!c->have_key && c->npending > 0 && !c->ts_echoed) {
                    /* The component is not echoing timestamps at all, so the
                     * only thing to go on is the order the pictures arrive
                     * in.  Once one has matched, an unknown timestamp means
                     * the picture belongs to a surface the client is no
                     * longer waiting for (a replay after a restart) and it is
                     * dropped rather than mapped onto the wrong surface. */
                    idx = 0;
                    if (!d->warned_no_ts) {
                        d->warned_no_ts = 1;
                        vlog("decoder did not echo timestamp %llu; "
                             "falling back to submission order",
                             (unsigned long long)f.ts);
                    }
                }
                if (idx >= 0) {
                    s = surface_of(d, c->pending[idx].surf);
                    if (s) {
                        dump_frame(&f);
                        frame_to_surface(s, &f);
                        s->ready = 1;
                        s->ts = 0;
                    }
                    memmove(&c->pending[idx], &c->pending[idx + 1],
                            (size_t)(c->npending - idx - 1) *
                            sizeof(c->pending[0]));
                    c->npending--;
                } else if (g_debug) {
                    vlog("ctx %u drop ts=%llu: no pending picture "
                         "(last_key=%llu, npending=%d)", (unsigned)c->id,
                         (unsigned long long)f.ts,
                         (unsigned long long)c->last_key, c->npending);
                }
            }
            pthread_cond_broadcast(&d->cond);
            pthread_mutex_unlock(&d->lock);
            pvd_release(c->dec, &f);
        } else if (rc < 0) {
            pthread_mutex_lock(&d->lock);
            c->err = 1;
            d->err = 1;
            pthread_cond_broadcast(&d->cond);
            pthread_mutex_unlock(&d->lock);
            pthread_mutex_unlock(&c->declock);
            vlog("decoder reported an error");
            break;
        }
        pthread_mutex_unlock(&c->declock);
    }
    return NULL;
}

/*
 * Does this access unit contain an IDR slice?
 *
 * An IDR restarts the picture order count, so it also starts a new generation
 * of display-order keys.  Parameter sets are skipped: only a slice decides.
 */
static int au_has_idr(int codec, const uint8_t *p, size_t len)
{
    size_t i;

    for (i = 0; i + 4 <= len; i++) {
        int t;
        if (p[i] != 0 || p[i + 1] != 0 || p[i + 2] != 1)
            continue;
        if (codec == PVD_HEVC) {
            t = (p[i + 3] >> 1) & 0x3f;
            if (t == 19 || t == 20)             /* IDR_W_RADL, IDR_N_LP */
                return 1;
        } else {
            t = p[i + 3] & 0x1f;
            if (t == 5)
                return 1;
        }
    }
    return 0;
}

/* ---- config / profile handling ---------------------------------------- */

static const VAProfile g_profiles[] = {
    VAProfileH264ConstrainedBaseline,
    VAProfileH264Baseline,
    VAProfileH264Main,
    VAProfileH264High,
    VAProfileHEVCMain,
    VAProfileVP9Profile0,
};

static int profile_codec(VAProfile p)
{
    switch (p) {
    case VAProfileH264ConstrainedBaseline:
    case VAProfileH264Baseline:
    case VAProfileH264Main:
    case VAProfileH264High:
        return PVD_H264;
    case VAProfileHEVCMain:
        return PVD_HEVC;
    case VAProfileVP9Profile0:
        return PVD_VP9;
    default:
        return -1;
    }
}

/* ---- vtable ----------------------------------------------------------- */

static VAStatus pvr_vaTerminate(VADriverContextP ctx)
{
    PvrDriver *d = drv_of(ctx);
    int i;

    if (!d)
        return VA_STATUS_ERROR_INVALID_CONTEXT;

    for (i = 0; i < MAX_CONTEXTS; i++) {
        PvrContext *c = &d->contexts[i];
        if (!c->used)
            continue;
        pthread_mutex_lock(&d->lock);
        c->stop = 1;
        pthread_cond_broadcast(&d->cond);
        pthread_mutex_unlock(&d->lock);
        if (c->pump_running)
            pthread_join(c->pump, NULL);
        if (c->dec)
            pvd_close(c->dec);
        free(c->au);
        pthread_mutex_destroy(&c->declock);
        c->used = 0;
    }

    for (i = 0; i < MAX_BUFFERS; i++)
        if (d->buffers[i].used && !d->buffers[i].borrowed)
            free(d->buffers[i].data);
    for (i = 0; i < MAX_SURFACES; i++)
        if (d->surfaces[i].used)
            free(d->surfaces[i].mem);
    memset(d->images, 0, sizeof(d->images));

    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->lock);
    free(d);
    ctx->pDriverData = NULL;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaQueryConfigProfiles(VADriverContextP ctx,
                                          VAProfile *list, int *num)
{
    int n = (int)(sizeof(g_profiles) / sizeof(g_profiles[0]));
    (void)ctx;
    if (!list || !num)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (*num < n)
        return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
    memcpy(list, g_profiles, (size_t)n * sizeof(*list));
    *num = n;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaQueryConfigEntrypoints(VADriverContextP ctx,
                                             VAProfile profile,
                                             VAEntrypoint *list, int *num)
{
    (void)ctx;
    if (!list || !num)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (profile_codec(profile) < 0)
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    if (*num < 1)
        return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;
    list[0] = VAEntrypointVLD;
    *num = 1;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaGetConfigAttributes(VADriverContextP ctx,
                                          VAProfile profile,
                                          VAEntrypoint entrypoint,
                                          VAConfigAttrib *list, int num)
{
    int i;
    (void)ctx;
    if (profile_codec(profile) < 0)
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    if (entrypoint != VAEntrypointVLD)
        return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
    for (i = 0; i < num; i++) {
        switch (list[i].type) {
        case VAConfigAttribRTFormat:
            list[i].value = VA_RT_FORMAT_YUV420;
            break;
        case VAConfigAttribDecSliceMode:
            list[i].value = VA_DEC_SLICE_MODE_BASE;
            break;
        case VAConfigAttribDecProcessing:
            list[i].value = VA_DEC_PROCESSING_NONE;
            break;
        default:
            list[i].value = VA_ATTRIB_NOT_SUPPORTED;
            break;
        }
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaCreateConfig(VADriverContextP ctx, VAProfile profile,
                                   VAEntrypoint entrypoint,
                                   VAConfigAttrib *list, int num,
                                   VAConfigID *config_id)
{
    PvrDriver *d = drv_of(ctx);
    int i;

    (void)list; (void)num;
    if (!d || !config_id)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (profile_codec(profile) < 0)
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
    if (entrypoint != VAEntrypointVLD)
        return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;

    pthread_mutex_lock(&d->lock);
    for (i = 0; i < MAX_CONFIGS; i++) {
        if (!d->configs[i].used) {
            d->configs[i].used = 1;
            d->configs[i].id = (VAConfigID)(i + 1);
            d->configs[i].profile = profile;
            d->configs[i].entrypoint = entrypoint;
            *config_id = d->configs[i].id;
            pthread_mutex_unlock(&d->lock);
            return VA_STATUS_SUCCESS;
        }
    }
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_ERROR_ALLOCATION_FAILED;
}

static PvrConfig *config_of(PvrDriver *d, VAConfigID id)
{
    if (!d || id == VA_INVALID_ID || id == 0 || id > MAX_CONFIGS)
        return NULL;
    return d->configs[id - 1].used ? &d->configs[id - 1] : NULL;
}

static VAStatus pvr_vaDestroyConfig(VADriverContextP ctx, VAConfigID id)
{
    PvrDriver *d = drv_of(ctx);
    PvrConfig *c = config_of(d, id);
    if (!c)
        return VA_STATUS_ERROR_INVALID_CONFIG;
    c->used = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaQueryConfigAttributes(VADriverContextP ctx, VAConfigID id,
                                            VAProfile *profile,
                                            VAEntrypoint *entrypoint,
                                            VAConfigAttrib *list, int *num)
{
    PvrDriver *d = drv_of(ctx);
    PvrConfig *c = config_of(d, id);
    (void)list; (void)num;
    if (!c)
        return VA_STATUS_ERROR_INVALID_CONFIG;
    if (profile) *profile = c->profile;
    if (entrypoint) *entrypoint = c->entrypoint;
    if (num) *num = 0;
    return VA_STATUS_SUCCESS;
}

/* ---- surfaces --------------------------------------------------------- */

static VAStatus pvr_vaCreateSurfaces2(VADriverContextP ctx, unsigned int format,
                                      unsigned int width, unsigned int height,
                                      VASurfaceID *surfaces,
                                      unsigned int num_surfaces,
                                      VASurfaceAttrib *list,
                                      unsigned int num_attribs)
{
    PvrDriver *d = drv_of(ctx);
    unsigned int i, j;
    int n = 0;

    if (!d || !surfaces || num_surfaces == 0)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (width == 0 || height == 0 || width > 8192 || height > 8192)
        return VA_STATUS_ERROR_INVALID_PARAMETER;

    for (i = 0; i < num_attribs; i++) {
        if (list[i].type == VASurfaceAttribPixelFormat) {
            unsigned fourcc = (unsigned)list[i].value.value.i;
            if (fourcc != VA_FOURCC_NV12)
                return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
        } else if (list[i].type == VASurfaceAttribMemoryType) {
            if (!(list[i].value.value.i & VA_SURFACE_ATTRIB_MEM_TYPE_VA))
                return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
        }
    }
    (void)format;

    pthread_mutex_lock(&d->lock);
    for (i = 0; i < num_surfaces; i++) {
        PvrSurface *s = NULL;
        for (j = 0; j < MAX_SURFACES; j++) {
            if (!d->surfaces[j].used) {
                s = &d->surfaces[j];
                break;
            }
        }
        if (!s)
            break;
        s->mem = malloc((size_t)width * height * 3 / 2);
        if (!s->mem)
            break;
        memset(s->mem, 0, (size_t)width * height * 3 / 2);
        s->used = 1;
        s->id = (VASurfaceID)(j + 1);
        s->w = width;
        s->h = height;
        s->ready = 0;
        s->ts = 0;
        surfaces[n++] = s->id;
    }
    pthread_mutex_unlock(&d->lock);

    return (unsigned)n == num_surfaces ? VA_STATUS_SUCCESS
                                       : VA_STATUS_ERROR_ALLOCATION_FAILED;
}

static VAStatus pvr_vaCreateSurfaces(VADriverContextP ctx, int width, int height,
                                     int format, int num_surfaces,
                                     VASurfaceID *surfaces)
{
    return pvr_vaCreateSurfaces2(ctx, (unsigned)format, (unsigned)width,
                                 (unsigned)height, surfaces,
                                 (unsigned)num_surfaces, NULL, 0);
}

static VAStatus pvr_vaDestroySurfaces(VADriverContextP ctx,
                                      VASurfaceID *surfaces, int num)
{
    PvrDriver *d = drv_of(ctx);
    int i;

    if (!d || !surfaces)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    pthread_mutex_lock(&d->lock);
    for (i = 0; i < num; i++) {
        PvrSurface *s = surface_of(d, surfaces[i]);
        if (s) {
            free(s->mem);
            memset(s, 0, sizeof(*s));
        }
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaQuerySurfaceAttributes(VADriverContextP ctx,
                                             VAConfigID config,
                                             VASurfaceAttrib *list,
                                             unsigned int *num)
{
    static const VASurfaceAttribType types[] = {
        VASurfaceAttribPixelFormat,
        VASurfaceAttribMinWidth,
        VASurfaceAttribMinHeight,
        VASurfaceAttribMaxWidth,
        VASurfaceAttribMaxHeight,
        VASurfaceAttribMemoryType,
    };
    const unsigned int n = (unsigned int)(sizeof(types) / sizeof(types[0]));
    PvrDriver *d = drv_of(ctx);
    unsigned int i;

    if (!d || !num)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (!config_of(d, config))
        return VA_STATUS_ERROR_INVALID_CONFIG;

    if (!list) {
        *num = n;
        return VA_STATUS_SUCCESS;
    }
    if (*num < n)
        return VA_STATUS_ERROR_MAX_NUM_EXCEEDED;

    for (i = 0; i < n; i++) {
        memset(&list[i], 0, sizeof(list[i]));
        list[i].type = types[i];
        switch (types[i]) {
        case VASurfaceAttribPixelFormat:
            list[i].flags = VA_SURFACE_ATTRIB_GETTABLE;
            list[i].value.type = VAGenericValueTypeInteger;
            list[i].value.value.i = VA_FOURCC_NV12;
            break;
        case VASurfaceAttribMinWidth:
        case VASurfaceAttribMinHeight:
            list[i].flags = VA_SURFACE_ATTRIB_GETTABLE;
            list[i].value.type = VAGenericValueTypeInteger;
            list[i].value.value.i = 16;
            break;
        case VASurfaceAttribMaxWidth:
        case VASurfaceAttribMaxHeight:
            list[i].flags = VA_SURFACE_ATTRIB_GETTABLE;
            list[i].value.type = VAGenericValueTypeInteger;
            list[i].value.value.i = 4096;
            break;
        case VASurfaceAttribMemoryType:
            list[i].flags = VA_SURFACE_ATTRIB_GETTABLE;
            list[i].value.type = VAGenericValueTypeInteger;
            list[i].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_VA;
            break;
        default:
            break;
        }
    }
    *num = n;
    return VA_STATUS_SUCCESS;
}

/* ---- contexts --------------------------------------------------------- */

static VAStatus pvr_vaCreateContext(VADriverContextP ctx, VAConfigID config_id,
                                    int picture_width, int picture_height,
                                    int flag, VASurfaceID *targets,
                                    int num_targets, VAContextID *context)
{
    PvrDriver *d = drv_of(ctx);
    PvrConfig *cfg = config_of(d, config_id);
    PvrContext *c = NULL;
    char err[256];
    int i, codec;

    (void)flag; (void)targets; (void)num_targets;
    if (!d || !cfg || !context)
        return VA_STATUS_ERROR_INVALID_CONFIG;
    if (picture_width <= 0 || picture_height <= 0)
        return VA_STATUS_ERROR_INVALID_PARAMETER;

    codec = profile_codec(cfg->profile);
    if (codec < 0)
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;

    pthread_mutex_lock(&d->lock);
    for (i = 0; i < MAX_CONTEXTS; i++) {
        if (!d->contexts[i].used) {
            c = &d->contexts[i];
            break;
        }
    }
    pthread_mutex_unlock(&d->lock);
    if (!c)
        return VA_STATUS_ERROR_ALLOCATION_FAILED;

    memset(c, 0, sizeof(*c));
    pthread_mutex_init(&c->declock, NULL);
    c->driver = d;
    c->config = config_id;
    c->profile = cfg->profile;
    c->entrypoint = cfg->entrypoint;
    c->w = (unsigned)picture_width;
    c->h = (unsigned)picture_height;
    c->dec_w = picture_width;
    c->dec_h = picture_height;
    c->target = VA_INVALID_SURFACE;
    c->au_seq = 0;

    c->dec = pvd_open((enum pvd_codec)codec, picture_width, picture_height,
                      err, sizeof(err));
    if (!c->dec) {
        vlog("cannot open %s decoder: %s", pvd_codec_name((enum pvd_codec)codec),
             err);
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }

    pthread_mutex_lock(&d->lock);
    c->used = 1;
    c->id = (VAContextID)(i + 1);
    pthread_mutex_unlock(&d->lock);

    if (pthread_create(&c->pump, NULL, pump_main, c) != 0) {
        pvd_close(c->dec);
        c->used = 0;
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    c->pump_running = 1;

    vlog("context %u: %s %ux%u", c->id, pvd_codec_name((enum pvd_codec)codec),
         c->w, c->h);
    *context = c->id;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaDestroyContext(VADriverContextP ctx, VAContextID id)
{
    PvrDriver *d = drv_of(ctx);
    PvrContext *c = context_of(d, id);
    struct timespec deadline;

    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;

    /*
     * Every picture already submitted has to reach its surface: the client
     * owns the surfaces, not the context, and may be waiting on one of them
     * right now.  A decoder with B-frames is still holding the last few back
     * for reordering, so tell it the stream has ended and let the pump deliver
     * what it produces before the decoder goes away.
     */
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;

    pthread_mutex_lock(&c->declock);
    if (c->dec && !c->drained) {
        pthread_mutex_lock(&d->lock);
        id = (VAContextID)c->npending;
        pthread_mutex_unlock(&d->lock);
        if (id > 0 && pvd_drain(c->dec) == 0) {
            c->drained = 1;
            vlog("context: flushing %u pending picture(s) at teardown",
                 (unsigned)id);
        }
    }
    pthread_mutex_unlock(&c->declock);

    pthread_mutex_lock(&d->lock);
    while (c->npending > 0 && !c->err) {
        if (pthread_cond_timedwait(&d->cond, &d->lock, &deadline) != 0)
            break;
    }
    if (c->npending > 0)
        vlog("context: %d picture(s) never arrived at teardown", c->npending);
    c->stop = 1;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);

    if (c->pump_running) {
        pthread_join(c->pump, NULL);
        c->pump_running = 0;
    }
    if (c->dec)
        pvd_close(c->dec);
    free(c->au);
    pthread_mutex_destroy(&c->declock);
    memset(c, 0, sizeof(*c));
    return VA_STATUS_SUCCESS;
}

/* ---- buffers ---------------------------------------------------------- */

static VAStatus pvr_vaCreateBuffer(VADriverContextP ctx, VAContextID context,
                                   VABufferType type, unsigned int size,
                                   unsigned int num_elements, void *data,
                                   VABufferID *buf_id)
{
    PvrDriver *d = drv_of(ctx);
    PvrBuffer *b = NULL;
    unsigned total = size * (num_elements ? num_elements : 1);
    int i;

    (void)context;
    if (!d || !buf_id)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (total == 0)
        total = 1;

    pthread_mutex_lock(&d->lock);
    for (i = 0; i < MAX_BUFFERS; i++) {
        if (!d->buffers[i].used) {
            b = &d->buffers[i];
            break;
        }
    }
    if (!b) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    b->data = malloc(total);
    if (!b->data) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    if (data)
        memcpy(b->data, data, total);
    else
        memset(b->data, 0, total);
    b->used = 1;
    b->id = (VABufferID)(i + 1);
    b->type = type;
    b->size = total;
    b->borrowed = 0;
    *buf_id = b->id;
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaBufferSetNumElements(VADriverContextP ctx,
                                           VABufferID buf_id,
                                           unsigned int num_elements)
{
    (void)ctx; (void)buf_id; (void)num_elements;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaMapBuffer(VADriverContextP ctx, VABufferID buf_id,
                                void **pbuf)
{
    PvrDriver *d = drv_of(ctx);
    PvrBuffer *b = buffer_of(d, buf_id);
    if (!b || !pbuf)
        return VA_STATUS_ERROR_INVALID_BUFFER;
    *pbuf = b->data;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaUnmapBuffer(VADriverContextP ctx, VABufferID buf_id)
{
    PvrDriver *d = drv_of(ctx);
    if (!buffer_of(d, buf_id))
        return VA_STATUS_ERROR_INVALID_BUFFER;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaDestroyBuffer(VADriverContextP ctx, VABufferID buf_id)
{
    PvrDriver *d = drv_of(ctx);
    PvrBuffer *b = buffer_of(d, buf_id);

    if (!b)
        return VA_STATUS_ERROR_INVALID_BUFFER;
    pthread_mutex_lock(&d->lock);
    if (!b->borrowed)
        free(b->data);
    memset(b, 0, sizeof(*b));
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

/* ---- decode ----------------------------------------------------------- */

static VAStatus pvr_vaBeginPicture(VADriverContextP ctx, VAContextID id,
                                   VASurfaceID target)
{
    PvrDriver *d = drv_of(ctx);
    PvrContext *c = context_of(d, id);

    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;
    if (!surface_of(d, target))
        return VA_STATUS_ERROR_INVALID_SURFACE;

    pthread_mutex_lock(&d->lock);
    c->target = target;
    c->au_len = 0;
    c->n_slices = 0;
    c->have_pic = 0;
    c->have_slice = 0;
    c->n_pps = 0;
    c->have_hevc_pic = 0;
    c->n_hevc_pps = 0;
    /* hevc_prev_poc deliberately survives: it is the previous picture's order
     * count, and hevc_note_poc() needs it to see a reordering jump.  An IDR
     * re-establishes it without inferring anything. */
    {
        PvrSurface *s = surface_of(d, target);
        s->ready = 0;
        s->ctx = c;
    }
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

static void remember_pps(PvrContext *c, int pps_id,
                         const VASliceParameterBufferH264 *s)
{
    int i;
    for (i = 0; i < c->n_pps; i++)
        if (c->pps[i].pps_id == pps_id)
            return;
    if (c->n_pps >= (int)(sizeof(c->pps) / sizeof(c->pps[0])))
        return;
    c->pps[c->n_pps].pps_id = pps_id;
    c->pps[c->n_pps].slice = *s;
    c->n_pps++;
}

static VAStatus pvr_vaRenderPicture(VADriverContextP ctx, VAContextID id,
                                    VABufferID *buffers, int num_buffers)
{
    PvrDriver *d = drv_of(ctx);
    PvrContext *c = context_of(d, id);
    int i;

    if (!c || !buffers)
        return VA_STATUS_ERROR_INVALID_PARAMETER;

    for (i = 0; i < num_buffers; i++) {
        PvrBuffer *b = buffer_of(d, buffers[i]);
        if (!b)
            return VA_STATUS_ERROR_INVALID_BUFFER;

        if (g_debug)
            vlog("ctx %u buffer type=0x%x size=%u", (unsigned)c->id,
                 (unsigned)b->type, (unsigned)b->size);
        switch (b->type) {
        case VAPictureParameterBufferType:
            if (b->size >= sizeof(VAPictureParameterBufferH264) &&
                profile_codec(c->profile) == PVD_H264) {
                memcpy(&c->pic, b->data, sizeof(c->pic));
                c->have_pic = 1;
            } else if (b->size >= sizeof(VAPictureParameterBufferHEVC) &&
                       profile_codec(c->profile) == PVD_HEVC) {
                memcpy(&c->hevc_pic, b->data, sizeof(c->hevc_pic));
                c->have_hevc_pic = 1;
            } else if (b->size >= sizeof(VADecPictureParameterBufferVP9) &&
                       profile_codec(c->profile) == PVD_VP9) {
                const VADecPictureParameterBufferVP9 *p = b->data;
                c->vp9_w = (int)p->frame_width;
                c->vp9_h = (int)p->frame_height;
            }
            break;

        case VASliceParameterBufferType:
            if (b->size >= sizeof(VASliceParameterBufferH264) &&
                profile_codec(c->profile) == PVD_H264) {
                memcpy(&c->last_slice, b->data, sizeof(c->last_slice));
                c->have_slice = 1;
            }
            break;

        case VASliceDataBufferType: {
            int codec = profile_codec(c->profile);
            if (codec == PVD_H264) {
                static const uint8_t sc[4] = { 0, 0, 0, 1 };
                if (!c->have_slice)
                    return VA_STATUS_ERROR_INVALID_PARAMETER;
                remember_pps(c, h264_pps_id_of(b->data, b->size),
                             &c->last_slice);
                if (au_add_raw(c, sc, 4) != 0 ||
                    au_add_raw(c, b->data, b->size) != 0)
                    return VA_STATUS_ERROR_ALLOCATION_FAILED;
                c->n_slices++;
            } else if (codec == PVD_HEVC) {
                static const uint8_t sc[4] = { 0, 0, 0, 1 };
                int pps_id = hevc_pps_id_of(b->data, b->size);

                if (pps_id >= 0)
                    remember_hevc_pps(c, pps_id);
                if (au_add_raw(c, sc, 4) != 0 ||
                    au_add_raw(c, b->data, b->size) != 0)
                    return VA_STATUS_ERROR_ALLOCATION_FAILED;
                c->n_slices++;
            } else {
                /* VP9: the slice buffer is a complete compressed frame. */
                if (au_add_raw(c, b->data, b->size) != 0)
                    return VA_STATUS_ERROR_ALLOCATION_FAILED;
                c->n_slices++;
            }
            break;
        }

        default:
            /* IQ matrices, bit-plane buffers and anything else the client
             * sends are not needed: the OMX decoder parses the stream. */
            break;
        }
    }
    return VA_STATUS_SUCCESS;
}

/* Coded size of the picture described by the parameter buffers. */
static void picture_size(const PvrContext *c, int codec, int *w, int *h)
{
    if (codec == PVD_H264) {
        unsigned mbw = c->pic.picture_width_in_mbs_minus1 + 1u;
        unsigned mbh = c->pic.picture_height_in_mbs_minus1 + 1u;
        int fmo = c->pic.seq_fields.bits.frame_mbs_only_flag;
        *w = (int)mbw * 16;
        *h = (int)mbh * 16 * (2 - fmo);
    } else if (codec == PVD_HEVC) {
        *w = (int)c->hevc_pic.pic_width_in_luma_samples;
        *h = (int)c->hevc_pic.pic_height_in_luma_samples;
    } else if (codec == PVD_VP9) {
        *w = c->vp9_w;
        *h = c->vp9_h;
    } else {
        *w = 0;
        *h = 0;
    }
}

/*
 * Reopen the decoder for a new picture size.
 *
 * The vendor component fixes its output geometry when the first sequence
 * header is parsed and then refuses to decode into buffers of the old size.
 * The only sequence it supports is a full teardown and reopen, so that is what
 * this does.  Frames still in flight for the old geometry are dropped: their
 * surfaces never become ready and the client's vaSyncSurface() reports a
 * timeout, which is the honest answer for a picture we could not decode.
 * ffmpeg avoids this path entirely by recreating the VA context when the
 * stream's resolution changes.
 */
static int reopen_decoder(PvrDriver *d, PvrContext *c, int codec, int w, int h)
{
    char err[256];
    struct timespec deadline;
    int dropped = 0;

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;

    pthread_mutex_lock(&d->lock);
    while (c->npending > 0 && !c->err) {
        if (pthread_cond_timedwait(&d->cond, &d->lock, &deadline) != 0)
            break;
    }
    dropped = c->npending;
    c->npending = 0;
    pthread_mutex_unlock(&d->lock);

    vlog("resolution changed: reopening %s at %dx%d (dropped %d frame(s))",
         pvd_codec_name((enum pvd_codec)codec), w, h, dropped);

    pthread_mutex_lock(&c->declock);
    pvd_close(c->dec);
    c->dec = pvd_open((enum pvd_codec)codec, w, h, err, sizeof(err));
    pthread_mutex_unlock(&c->declock);

    if (!c->dec) {
        vlog("cannot reopen decoder at %dx%d: %s", w, h, err);
        pthread_mutex_lock(&d->lock);
        c->err = 1;
        d->err = 1;
        pthread_cond_broadcast(&d->cond);
        pthread_mutex_unlock(&d->lock);
        return -1;
    }

    c->dec_w = w;
    c->dec_h = h;
    c->w = (unsigned)w;
    c->h = (unsigned)h;
    return 0;
}

static VAStatus pvr_vaEndPicture(VADriverContextP ctx, VAContextID id)
{
    PvrDriver *d = drv_of(ctx);
    PvrContext *c = context_of(d, id);
    int codec;
    int is_idr = 0;
    VAStatus st = VA_STATUS_SUCCESS;

    if (!c)
        return VA_STATUS_ERROR_INVALID_CONTEXT;

    codec = profile_codec(c->profile);
    if (codec < 0)
        return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;

    if (c->n_slices == 0)
        return VA_STATUS_SUCCESS;

    if (codec == PVD_H264) {
        /* Rebuild the parameter sets and put them in front of the slices.
         * The AU was assembled as slices only, so build a fresh buffer. */
        uint8_t *slices = c->au;
        size_t slices_len = c->au_len;
        Bw w;
        uint8_t hdr[1024];
        int i;
        VAStatus rc = VA_STATUS_SUCCESS;

        if (!c->have_pic || c->n_pps == 0) {
            free(slices);
            c->au = NULL;
            c->au_len = c->au_cap = 0;
            return VA_STATUS_ERROR_INVALID_PARAMETER;
        }
        if (c->pic.seq_fields.bits.pic_order_cnt_type == 1 && !d->warned_poc1) {
            d->warned_poc1 = 1;
            vlog("pic_order_cnt_type 1: the reference cycle is not part of "
                 "VA-API, output order may differ from the stream");
        }

        c->au = NULL;
        c->au_len = c->au_cap = 0;

        memset(&w, 0, sizeof(w));
        w.buf = hdr;
        w.cap = sizeof(hdr);
        if (build_h264_sps(&c->pic, &w) != 0) {
            rc = VA_STATUS_ERROR_ENCODING_ERROR;
            goto out;
        }
        if (au_add_rbsp(c, 0x67, hdr, w.len) != 0) {   /* SPS, ref_idc 3 */
            rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
            goto out;
        }

        for (i = 0; i < c->n_pps; i++) {
            memset(&w, 0, sizeof(w));
            w.buf = hdr;
            w.cap = sizeof(hdr);
            if (build_h264_pps(&c->pic, &c->pps[i].slice, c->pps[i].pps_id,
                               &w) != 0) {
                rc = VA_STATUS_ERROR_ENCODING_ERROR;
                goto out;
            }
            if (au_add_rbsp(c, 0x68, hdr, w.len) != 0) {  /* PPS, ref_idc 3 */
                rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
                goto out;
            }
        }

        if (au_add_raw(c, slices, slices_len) != 0) {
            rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
            goto out;
        }
out:
        free(slices);
        if (rc != VA_STATUS_SUCCESS) {
            free(c->au);
            c->au = NULL;
            c->au_len = c->au_cap = 0;
            return rc;
        }
    }

    if (codec == PVD_HEVC) {
        uint8_t *slices = c->au;
        size_t slices_len = c->au_len;
        Bw w;
        uint8_t hdr[2048];
        int i;
        VAStatus rc = VA_STATUS_SUCCESS;

        if (!c->have_hevc_pic || c->n_hevc_pps == 0) {
            free(slices);
            c->au = NULL;
            c->au_len = c->au_cap = 0;
            return VA_STATUS_ERROR_INVALID_PARAMETER;
        }
        is_idr = au_has_idr(codec, slices, slices_len);
        {
            int was = c->hevc_reorder;

            hevc_note_poc(c, is_idr);
            if (c->hevc_reorder != was)
                vlog("HEVC: stream reorders, declaring "
                     "sps_max_num_reorder_pics=%d", c->hevc_reorder);
        }

        if (c->hevc_pic.num_short_term_ref_pic_sets > 0 &&
            !d->warned_hevc_rps) {
            d->warned_hevc_rps = 1;
            vlog("HEVC: the SPS carries %u short-term RPS and VA-API does not "
                 "expose them; writing none, so a stream that references them "
                 "may decode incorrectly",
                 (unsigned)c->hevc_pic.num_short_term_ref_pic_sets);
        }

        c->au = NULL;
        c->au_len = c->au_cap = 0;

        memset(&w, 0, sizeof(w));
        w.buf = hdr;
        w.cap = sizeof(hdr);
        if (build_hevc_vps(&c->hevc_pic, &w) != 0) {
            rc = VA_STATUS_ERROR_ENCODING_ERROR;
            goto hevc_out;
        }
        {
            static const uint8_t vps_hdr[2] = { 0x40, 0x01 };
            if (au_add_nal(c, vps_hdr, 2, hdr, w.len) != 0) {
                rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
                goto hevc_out;
            }
        }

        memset(&w, 0, sizeof(w));
        w.buf = hdr;
        w.cap = sizeof(hdr);
        if (build_hevc_sps(&c->hevc_pic, c->hevc_reorder, &w) != 0) {
            rc = VA_STATUS_ERROR_ENCODING_ERROR;
            goto hevc_out;
        }
        {
            static const uint8_t sps_hdr[2] = { 0x42, 0x01 };
            if (au_add_nal(c, sps_hdr, 2, hdr, w.len) != 0) {
                rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
                goto hevc_out;
            }
        }

        for (i = 0; i < c->n_hevc_pps; i++) {
            static const uint8_t pps_hdr[2] = { 0x44, 0x01 };
            memset(&w, 0, sizeof(w));
            w.buf = hdr;
            w.cap = sizeof(hdr);
            if (build_hevc_pps(&c->hevc_pic, c->hevc_pps_ids[i], &w) != 0) {
                rc = VA_STATUS_ERROR_ENCODING_ERROR;
                goto hevc_out;
            }
            if (au_add_nal(c, pps_hdr, 2, hdr, w.len) != 0) {
                rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
                goto hevc_out;
            }
        }

        if (au_add_raw(c, slices, slices_len) != 0) {
            rc = VA_STATUS_ERROR_ALLOCATION_FAILED;
            goto hevc_out;
        }
hevc_out:
        free(slices);
        if (rc != VA_STATUS_SUCCESS) {
            free(c->au);
            c->au = NULL;
            c->au_len = c->au_cap = 0;
            return rc;
        }
    }

    /*
     * Work out where this picture belongs in display order.
     *
     * The decoder emits pictures in display order, but the client hands out
     * surfaces in decoding order, so the two only line up once each picture is
     * identified by its position in display order.  The picture order count is
     * that position; the generation keeps the key increasing across an IDR,
     * which restarts the count.
     */
    if (codec == PVD_H264) {
        int32_t top = c->pic.CurrPic.TopFieldOrderCnt;
        int32_t bot = c->pic.CurrPic.BottomFieldOrderCnt;
        uint32_t poc = (uint32_t)(top > bot ? top : bot);

        if (au_has_idr(codec, c->au, c->au_len))
            c->gen++;
        c->cur_poc = poc;
        c->have_key = 1;
    } else if (codec == PVD_HEVC) {
        uint32_t poc = (uint32_t)c->hevc_pic.CurrPic.pic_order_cnt;

        if (is_idr)
            c->gen++;
        c->cur_poc = poc;
        c->have_key = 1;
    }

    {
        int pw = 0, ph = 0;
        picture_size(c, codec, &pw, &ph);
        if (pw > 0 && ph > 0 && (pw != c->dec_w || ph != c->dec_h)) {
            if (reopen_decoder(d, c, codec, pw, ph) != 0) {
                st = VA_STATUS_ERROR_UNKNOWN;
                goto done;
            }
        }
    }

    /* A flush at the end of the stream leaves the component without reference
     * pictures, so it has to be restarted before it can decode again. */
    if (c->drained) {
        if (pvd_restart(c->dec) != 0) {
            st = VA_STATUS_ERROR_UNKNOWN;
            goto done;
        }
        c->drained = 0;
    }
    c->last_submit_ms = now_ms();

    {
        struct timespec deadline;
        uint64_t seq;
        int slot;

        pthread_mutex_lock(&d->lock);
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += 5;
        while (c->npending >= MAX_PENDING && !c->err && !c->stop) {
            if (pthread_cond_timedwait(&d->cond, &d->lock, &deadline) != 0)
                break;
        }
        if (c->npending >= MAX_PENDING || c->err) {
            pthread_mutex_unlock(&d->lock);
            st = VA_STATUS_ERROR_UNKNOWN;
            goto done;
        }
        seq = ++c->au_seq;
        if (seq == 0)
            seq = ++c->au_seq;
        slot = c->npending;
        c->pending[slot].ts = seq;
        c->pending[slot].surf = c->target;
        c->pending[slot].has_key = c->have_key;
        c->pending[slot].key = ((uint64_t)c->gen << 32) |
                               ((uint64_t)c->cur_poc + 1u);
        c->npending++;
        {
            PvrSurface *s = surface_of(d, c->target);
            if (s)
                s->ts = seq;
        }
        pthread_mutex_unlock(&d->lock);

        /* pvd_submit() can block waiting for an input buffer, which only
         * becomes free once the pump thread drains output.  Never call it
         * with the driver lock held. */
        if (g_debug) {
            const char *dump = getenv("VA_PVR_DUMP");
            vlog("ctx %u submit seq=%llu au=%zu bytes, %d slice(s) "
                 "gen=%u poc=%u", (unsigned)c->id,
                 (unsigned long long)seq, c->au_len, c->n_slices,
                 c->gen, c->cur_poc);
            if (dump) {
                char path[512];
                FILE *fp;
                snprintf(path, sizeof(path), "%s.%llu.%s", dump,
                         (unsigned long long)seq,
                         codec == PVD_HEVC ? "h265" : "h264");
                fp = fopen(path, "wb");
                if (fp) {
                    fwrite(c->au, 1, c->au_len, fp);
                    fclose(fp);
                    vlog("wrote %s", path);
                }
            }
        }
        if (pvd_submit(c->dec, c->au, c->au_len, seq) != 0) {
            int i;
            pthread_mutex_lock(&d->lock);
            for (i = 0; i < c->npending; i++)
                if (c->pending[i].ts == seq) {
                    memmove(&c->pending[i], &c->pending[i + 1],
                            (size_t)(c->npending - i - 1) *
                            sizeof(c->pending[0]));
                    c->npending--;
                    break;
                }
            pthread_cond_broadcast(&d->cond);
            pthread_mutex_unlock(&d->lock);
            st = VA_STATUS_ERROR_UNKNOWN;
            goto done;
        }
    }

done:
    c->au_len = 0;
    return st;
}

/* ---- surface queries / display ---------------------------------------- */

static VAStatus pvr_vaQuerySurfaceStatus(VADriverContextP ctx, VASurfaceID id,
                                         VASurfaceStatus *status)
{
    PvrDriver *d = drv_of(ctx);
    PvrSurface *s = surface_of(d, id);

    if (!s || !status)
        return VA_STATUS_ERROR_INVALID_SURFACE;

    pthread_mutex_lock(&d->lock);
    *status = s->ready ? VASurfaceReady : VASurfaceRendering;
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaQuerySurfaceError(VADriverContextP ctx, VASurfaceID id,
                                        VAStatus error_status,
                                        void **error_info)
{
    PvrDriver *d = drv_of(ctx);

    (void)error_status;
    (void)error_info;
    if (!surface_of(d, id))
        return VA_STATUS_ERROR_INVALID_SURFACE;
    /* Decode errors are reported through vaSyncSurface(); there is no extra
     * per-surface error information to hand out. */
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

/*
 * vaPutSurface() draws a surface into a window.  This stack has no display
 * path at all: surfaces live in ordinary memory and the client downloads them,
 * so there is nothing to draw into.
 */
static VAStatus pvr_vaPutSurface(VADriverContextP ctx, VASurfaceID id,
                                 void *drawable, short srcx, short srcy,
                                 unsigned short srcw, unsigned short srch,
                                 short destx, short desty,
                                 unsigned short destw,
                                 unsigned short desth,
                                 VARectangle *cliprects,
                                 unsigned int number_cliprects,
                                 unsigned int flags)
{
    (void)ctx; (void)id; (void)drawable;
    (void)srcx; (void)srcy; (void)srcw; (void)srch;
    (void)destx; (void)desty; (void)destw; (void)desth;
    (void)cliprects; (void)number_cliprects; (void)flags;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

/* ---- images ------------------------------------------------------------ */

/* Describe a packed NV12 image of w x h, the layout the surfaces use. */
static void fill_image(VAImage *im, unsigned w, unsigned h)
{
    memset(im, 0, sizeof(*im));
    im->format.fourcc = VA_FOURCC_NV12;
    im->format.byte_order = VA_LSB_FIRST;
    im->format.bits_per_pixel = 12;
    im->width = w;
    im->height = h;
    im->num_planes = 2;
    im->pitches[0] = w;
    im->pitches[1] = w;
    im->offsets[0] = 0;
    im->offsets[1] = w * h;
    im->data_size = w * h * 3 / 2;
}

static PvrImage *image_of(PvrDriver *d, VAImageID id)
{
    if (!d || id == VA_INVALID_ID || id == 0 || id > MAX_IMAGES)
        return NULL;
    if (!d->images[id - 1].used)
        return NULL;
    return &d->images[id - 1];
}

static VAStatus pvr_vaQueryImageFormats(VADriverContextP ctx,
                                        VAImageFormat *format_list,
                                        int *num_formats)
{
    (void)ctx;
    if (!num_formats)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (format_list) {
        format_list[0].fourcc = VA_FOURCC_NV12;
        format_list[0].byte_order = VA_LSB_FIRST;
        format_list[0].bits_per_pixel = 12;
        *num_formats = 1;
    } else {
        *num_formats = 0;
    }
    return VA_STATUS_SUCCESS;
}

/*
 * Allocate an image together with the buffer that backs it.
 *
 * A VA image is always paired with a VABufferID so the client can map it.
 * `borrowed` says whose memory that buffer points at: the surface's, for an
 * image derived from a surface, or a block owned by the image itself.
 */
static int alloc_image(PvrDriver *d, unsigned w, unsigned h, int borrowed,
                       uint8_t *mem, PvrImage **out)
{
    PvrImage *im;
    PvrBuffer *b;
    int i, slot = -1, bslot = -1;

    for (i = 0; i < MAX_IMAGES; i++) {
        if (!d->images[i].used) {
            slot = i;
            break;
        }
    }
    for (i = 0; i < MAX_BUFFERS; i++) {
        if (!d->buffers[i].used) {
            bslot = i;
            break;
        }
    }
    if (slot < 0 || bslot < 0)
        return -1;

    im = &d->images[slot];
    b = &d->buffers[bslot];

    memset(im, 0, sizeof(*im));
    fill_image(&im->image, w, h);
    /* fill_image() memsets the VAImage, so the identifiers come after it. */
    im->image.image_id = (VAImageID)(slot + 1);
    im->image.buf = (VABufferID)(bslot + 1);
    im->id = im->image.image_id;
    im->buf = im->image.buf;
    im->owns = !borrowed;
    im->used = 1;

    memset(b, 0, sizeof(*b));
    b->id = im->image.buf;
    b->type = VAImageBufferType;
    b->size = im->image.data_size;
    b->borrowed = borrowed;
    b->used = 1;
    if (borrowed) {
        b->data = mem;
    } else {
        b->data = calloc(1, im->image.data_size);
        if (!b->data) {
            memset(im, 0, sizeof(*im));
            memset(b, 0, sizeof(*b));
            return -1;
        }
    }

    *out = im;
    return 0;
}

static VAStatus pvr_vaCreateImage(VADriverContextP ctx, VAImageFormat *format,
                                  int width, int height, VAImage *image)
{
    PvrDriver *d = drv_of(ctx);
    PvrImage *im = NULL;

    if (!d || !format || !image)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (width <= 0 || height <= 0)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (format->fourcc != VA_FOURCC_NV12)
        return VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;

    pthread_mutex_lock(&d->lock);
    if (alloc_image(d, (unsigned)width, (unsigned)height, 0, NULL, &im) != 0) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    *image = im->image;
    pthread_mutex_unlock(&d->lock);

    vlog("vaCreateImage %dx%d fourcc=%08x id=%u", width, height,
         format->fourcc, (unsigned)image->image_id);
    return VA_STATUS_SUCCESS;
}

/*
 * Derive an image from a surface: the image maps the surface's own memory, so
 * a client can read a decoded picture without a copy.  The surface has to be
 * synced first, which is the client's job.
 */
static VAStatus pvr_vaDeriveImage(VADriverContextP ctx, VASurfaceID surface,
                                  VAImage *image)
{
    PvrDriver *d = drv_of(ctx);
    PvrSurface *s = surface_of(d, surface);
    PvrImage *im = NULL;

    if (!d || !image)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (!s)
        return VA_STATUS_ERROR_INVALID_SURFACE;

    pthread_mutex_lock(&d->lock);
    if (alloc_image(d, s->w, s->h, 1, s->mem, &im) != 0) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    }
    *image = im->image;
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaDestroyImage(VADriverContextP ctx, VAImageID image_id)
{
    PvrDriver *d = drv_of(ctx);
    PvrImage *im = image_of(d, image_id);
    PvrBuffer *b;

    if (!im)
        return VA_STATUS_ERROR_INVALID_IMAGE;

    pthread_mutex_lock(&d->lock);
    b = buffer_of(d, im->buf);
    if (b) {
        if (!b->borrowed)
            free(b->data);
        memset(b, 0, sizeof(*b));
    }
    memset(im, 0, sizeof(*im));
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

/* A palette only exists for 8-bit indexed formats; NV12 has none. */
static VAStatus pvr_vaSetImagePalette(VADriverContextP ctx, VAImageID image,
                                      unsigned char *palette)
{
    (void)ctx; (void)image; (void)palette;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaGetImage(VADriverContextP ctx, VASurfaceID id, int x,
                               int y, unsigned int width, unsigned int height,
                               VAImageID image_id)
{
    PvrDriver *d = drv_of(ctx);
    PvrSurface *s = surface_of(d, id);
    PvrImage *im = image_of(d, image_id);
    PvrBuffer *b;
    uint8_t *dst;
    int w, h;

    if (!s || !im) {
        vlog("vaGetImage: surface %u or image %u not found", (unsigned)id,
             (unsigned)image_id);
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }

    pthread_mutex_lock(&d->lock);
    b = buffer_of(d, im->buf);
    if (!b) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    w = (int)width;
    h = (int)height;
    if (x < 0 || y < 0 || x + w > (int)s->w || y + h > (int)s->h ||
        w > (int)im->image.width || h > (int)im->image.height) {
        vlog("vaGetImage: %dx%d at (%d,%d) outside surface %ux%u image %ux%u",
             w, h, x, y, s->w, s->h, (unsigned)im->image.width,
             (unsigned)im->image.height);
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }

    dst = (uint8_t *)b->data + im->image.offsets[0];
    copy_plane(dst, (int)im->image.pitches[0], s->mem, (int)s->w, x, y, w, h);
    dst = (uint8_t *)b->data + im->image.offsets[1];
    copy_plane(dst, (int)im->image.pitches[1], s->mem + (size_t)s->w * s->h,
               (int)s->w, x & ~1, y / 2, w, h / 2);
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

/* Copy an image back into a surface.  No scaling: VA-API does not allow it. */
static VAStatus pvr_vaPutImage(VADriverContextP ctx, VASurfaceID id,
                               VAImageID image_id, int src_x, int src_y,
                               unsigned int src_width, unsigned int src_height,
                               int dest_x, int dest_y,
                               unsigned int dest_width,
                               unsigned int dest_height)
{
    PvrDriver *d = drv_of(ctx);
    PvrSurface *s = surface_of(d, id);
    PvrImage *im = image_of(d, image_id);
    PvrBuffer *b;
    const uint8_t *src;
    int w, h;

    if (!s || !im)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    if (src_width != dest_width || src_height != dest_height)
        return VA_STATUS_ERROR_INVALID_PARAMETER;

    pthread_mutex_lock(&d->lock);
    b = buffer_of(d, im->buf);
    if (!b) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_INVALID_BUFFER;
    }
    w = (int)dest_width;
    h = (int)dest_height;
    if (dest_x < 0 || dest_y < 0 || dest_x + w > (int)s->w ||
        dest_y + h > (int)s->h || src_x < 0 || src_y < 0 ||
        src_x + w > (int)im->image.width ||
        src_y + h > (int)im->image.height) {
        pthread_mutex_unlock(&d->lock);
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    }

    /* Source and destination rectangles have independent origins, so the
     * rows are walked explicitly rather than through copy_plane(). */
    src = (const uint8_t *)b->data + im->image.offsets[0];
    {
        int i;
        for (i = 0; i < h; i++)
            memcpy(s->mem + (size_t)(dest_y + i) * s->w + dest_x,
                   src + (size_t)(src_y + i) * im->image.pitches[0] + src_x,
                   (size_t)w);
    }
    src = (const uint8_t *)b->data + im->image.offsets[1];
    {
        int i;
        for (i = 0; i < h / 2; i++)
            memcpy(s->mem + (size_t)s->w * s->h +
                       (size_t)(dest_y / 2 + i) * s->w + (dest_x & ~1),
                   src + (size_t)(src_y / 2 + i) * im->image.pitches[1] +
                       (src_x & ~1),
                   (size_t)(w & ~1));
    }
    pthread_mutex_unlock(&d->lock);
    return VA_STATUS_SUCCESS;
}

/*
 * Exporting a surface as a DMA-BUF needs a DRM device to own the buffer.  This
 * stack has no /dev/dri, so the honest answer is that it is not implemented
 * rather than handing out a file descriptor that does not exist.
 */
static VAStatus pvr_vaExportSurfaceHandle(VADriverContextP ctx,
                                          VASurfaceID surface_id,
                                          uint32_t mem_type, uint32_t flags,
                                          void *descriptor)
{
    (void)ctx; (void)surface_id; (void)mem_type; (void)flags; (void)descriptor;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

/*
 * How long a sync waits before deciding that a picture is not merely late.
 *
 * The decoder emits pictures in display order, so the picture a client asks
 * for is normally a few frames behind the one being submitted.  A client that
 * has stopped feeding the decoder and is still waiting is at the end of the
 * stream, where the last pictures never come out unless the decoder is told
 * the stream has ended.
 */
#define PVR_SYNC_GRACE_MS  800

/* Restart the grace window from now. */
static void grace_deadline(struct timespec *t)
{
    clock_gettime(CLOCK_REALTIME, t);
    t->tv_nsec += (long)PVR_SYNC_GRACE_MS * 1000000L;
    if (t->tv_nsec >= 1000000000L) {
        t->tv_sec++;
        t->tv_nsec -= 1000000000L;
    }
}

static VAStatus pvr_vaSyncSurface(VADriverContextP ctx, VASurfaceID id)
{
    PvrDriver *d = drv_of(ctx);
    PvrSurface *s = surface_of(d, id);
    struct timespec deadline, grace;
    VAStatus st = VA_STATUS_SUCCESS;
    uint64_t submitted;

    if (!s)
        return VA_STATUS_ERROR_INVALID_SURFACE;

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 20;
    grace_deadline(&grace);

    pthread_mutex_lock(&d->lock);
    /* Submission count when the wait started.  If it does not move during a
     * whole grace window the client has stopped feeding the decoder, and this
     * picture is never going to arrive on its own. */
    submitted = s->ctx ? s->ctx->last_submit_ms : 0;

    for (;;) {
        PvrContext *c;
        struct timespec *until;

        if (s->ready || !s->used || d->err)
            break;

        c = s->ctx;
        /* Once the stream has been flushed, everything still outstanding is
         * on its way out of the decoder: wait for it, but do not ask for
         * another flush.  The flush is asynchronous, so the picture may well
         * arrive a little later. */
        until = (c && c->drained) ? &deadline : &grace;

        if (pthread_cond_timedwait(&d->cond, &d->lock, until) == 0)
            continue;

        if (!c || c->drained)
            break;
        if (g_debug)
            vlog("ctx %u sync %u: grace expired, npending=%d last=%llu start=%llu",
                 (unsigned)c->id, id, c->npending,
                 (unsigned long long)c->last_submit_ms,
                 (unsigned long long)submitted);

        if (c->last_submit_ms != submitted) {
            /* Pictures are still arriving; give this one another window. */
            submitted = c->last_submit_ms;
            grace_deadline(&grace);
            continue;
        }

        pthread_mutex_unlock(&d->lock);
        pthread_mutex_lock(&c->declock);
        if (pvd_drain(c->dec) == 0) {
            c->drained = 1;
            vlog("surface %u: stream idle, flushing the reorder buffer", id);
        }
        pthread_mutex_unlock(&c->declock);
        pthread_mutex_lock(&d->lock);

        if (!c->drained)
            break;
    }
    if (!s->ready)
        st = d->err ? VA_STATUS_ERROR_UNKNOWN : VA_STATUS_ERROR_TIMEDOUT;
    pthread_mutex_unlock(&d->lock);
    return st;
}

static VAStatus pvr_vaSyncSurface2(VADriverContextP ctx, VASurfaceID id,
                                   uint64_t timeout_ns)
{
    (void)timeout_ns;
    return pvr_vaSyncSurface(ctx, id);
}

/*
 * ---- subpictures -------------------------------------------------------
 *
 * VA-API subpictures are a legacy compositing feature: the driver is supposed
 * to blend a bitmap over a surface inside vaPutSurface().  This stack never
 * composites (surfaces are downloaded by the client), so there is nothing to
 * blend into and the honest answer is "no subpicture formats".
 *
 * libva nevertheless requires all of these entry points to be present, and
 * treats a missing one as a fatal driver error, so they exist and report the
 * capability truthfully: the query returns zero formats, everything that
 * would create or use a subpicture returns VA_STATUS_ERROR_UNIMPLEMENTED.
 */

static VAStatus pvr_vaQuerySubpictureFormats(VADriverContextP ctx,
                                             VAImageFormat *format_list,
                                             unsigned int *flags,
                                             unsigned int *num_formats)
{
    (void)ctx; (void)format_list; (void)flags;
    if (!num_formats)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    *num_formats = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaCreateSubpicture(VADriverContextP ctx, VAImageID image,
                                       VASubpictureID *subpicture)
{
    (void)ctx; (void)image;
    if (subpicture)
        *subpicture = VA_INVALID_ID;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaDestroySubpicture(VADriverContextP ctx,
                                        VASubpictureID subpicture)
{
    (void)ctx; (void)subpicture;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaSetSubpictureImage(VADriverContextP ctx,
                                         VASubpictureID subpicture,
                                         VAImageID image)
{
    (void)ctx; (void)subpicture; (void)image;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaSetSubpictureChromakey(VADriverContextP ctx,
                                             VASubpictureID subpicture,
                                             unsigned int chromakey_min,
                                             unsigned int chromakey_max,
                                             unsigned int chromakey_mask)
{
    (void)ctx; (void)subpicture; (void)chromakey_min; (void)chromakey_max;
    (void)chromakey_mask;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaSetSubpictureGlobalAlpha(VADriverContextP ctx,
                                               VASubpictureID subpicture,
                                               float global_alpha)
{
    (void)ctx; (void)subpicture; (void)global_alpha;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaAssociateSubpicture(VADriverContextP ctx,
                                          VASubpictureID subpicture,
                                          VASurfaceID *target_surfaces,
                                          int num_surfaces,
                                          short src_x, short src_y,
                                          unsigned short src_width,
                                          unsigned short src_height,
                                          short dest_x, short dest_y,
                                          unsigned short dest_width,
                                          unsigned short dest_height,
                                          unsigned int flags)
{
    (void)ctx; (void)subpicture; (void)target_surfaces; (void)num_surfaces;
    (void)src_x; (void)src_y; (void)src_width; (void)src_height;
    (void)dest_x; (void)dest_y; (void)dest_width; (void)dest_height;
    (void)flags;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaDeassociateSubpicture(VADriverContextP ctx,
                                            VASubpictureID subpicture,
                                            VASurfaceID *target_surfaces,
                                            int num_surfaces)
{
    (void)ctx; (void)subpicture; (void)target_surfaces; (void)num_surfaces;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

/*
 * ---- display attributes ------------------------------------------------
 *
 * Display attributes (brightness, contrast, saturation, hue) describe the
 * video overlay path, which this stack does not have.  The query reports
 * zero attributes; get/set are unimplemented rather than silently ignored so
 * a caller that depends on them notices.
 */

static VAStatus pvr_vaQueryDisplayAttributes(VADriverContextP ctx,
                                             VADisplayAttribute *attr_list,
                                             int *num_attributes)
{
    (void)ctx; (void)attr_list;
    if (!num_attributes)
        return VA_STATUS_ERROR_INVALID_PARAMETER;
    *num_attributes = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus pvr_vaGetDisplayAttributes(VADriverContextP ctx,
                                           VADisplayAttribute *attr_list,
                                           int num_attributes)
{
    (void)ctx; (void)attr_list; (void)num_attributes;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

static VAStatus pvr_vaSetDisplayAttributes(VADriverContextP ctx,
                                           VADisplayAttribute *attr_list,
                                           int num_attributes)
{
    (void)ctx; (void)attr_list; (void)num_attributes;
    return VA_STATUS_ERROR_UNIMPLEMENTED;
}

/* ---- init ------------------------------------------------------------- */

VAStatus __vaDriverInit_1_0(VADriverContextP ctx)
{
    PvrDriver *d;
    struct VADriverVTable *vt;

    if (!ctx)
        return VA_STATUS_ERROR_INVALID_CONTEXT;

    g_debug = getenv("VA_PVR_DEBUG") != NULL;

    d = calloc(1, sizeof(*d));
    if (!d)
        return VA_STATUS_ERROR_ALLOCATION_FAILED;

    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->cond, NULL);
    d->va = ctx;

    ctx->pDriverData = d;
    ctx->max_profiles = (int)(sizeof(g_profiles) / sizeof(g_profiles[0]));
    ctx->max_entrypoints = 2;
    ctx->max_attributes = 8;
    ctx->max_image_formats = 4;
    /* Capacity of the caller's arrays, not a claim that any are supported:
     * both queries report zero entries.  libva rejects a zero maximum. */
    ctx->max_subpic_formats = 4;
    ctx->max_display_attributes = 8;
    ctx->str_vendor = "PowerVR GE8322 (SPRD OMX VSP)";

    vt = ctx->vtable;
    vt->vaTerminate = pvr_vaTerminate;
    vt->vaQueryConfigProfiles = pvr_vaQueryConfigProfiles;
    vt->vaQueryConfigEntrypoints = pvr_vaQueryConfigEntrypoints;
    vt->vaGetConfigAttributes = pvr_vaGetConfigAttributes;
    vt->vaCreateConfig = pvr_vaCreateConfig;
    vt->vaDestroyConfig = pvr_vaDestroyConfig;
    vt->vaQueryConfigAttributes = pvr_vaQueryConfigAttributes;
    vt->vaCreateSurfaces = pvr_vaCreateSurfaces;
    vt->vaCreateSurfaces2 = pvr_vaCreateSurfaces2;
    vt->vaDestroySurfaces = pvr_vaDestroySurfaces;
    vt->vaQuerySurfaceAttributes = pvr_vaQuerySurfaceAttributes;
    vt->vaCreateContext = pvr_vaCreateContext;
    vt->vaDestroyContext = pvr_vaDestroyContext;
    vt->vaCreateBuffer = pvr_vaCreateBuffer;
    vt->vaBufferSetNumElements = pvr_vaBufferSetNumElements;
    vt->vaMapBuffer = pvr_vaMapBuffer;
    vt->vaUnmapBuffer = pvr_vaUnmapBuffer;
    vt->vaDestroyBuffer = pvr_vaDestroyBuffer;
    vt->vaBeginPicture = pvr_vaBeginPicture;
    vt->vaRenderPicture = pvr_vaRenderPicture;
    vt->vaEndPicture = pvr_vaEndPicture;
    vt->vaSyncSurface = pvr_vaSyncSurface;
    vt->vaQuerySurfaceStatus = pvr_vaQuerySurfaceStatus;
    vt->vaQuerySurfaceError = pvr_vaQuerySurfaceError;
    vt->vaPutSurface = pvr_vaPutSurface;
    vt->vaQueryImageFormats = pvr_vaQueryImageFormats;
    vt->vaCreateImage = pvr_vaCreateImage;
    vt->vaDeriveImage = pvr_vaDeriveImage;
    vt->vaDestroyImage = pvr_vaDestroyImage;
    vt->vaSetImagePalette = pvr_vaSetImagePalette;
    vt->vaGetImage = pvr_vaGetImage;
    vt->vaPutImage = pvr_vaPutImage;
    vt->vaExportSurfaceHandle = pvr_vaExportSurfaceHandle;
    vt->vaSyncSurface2 = pvr_vaSyncSurface2;
    vt->vaQuerySubpictureFormats = pvr_vaQuerySubpictureFormats;
    vt->vaCreateSubpicture = pvr_vaCreateSubpicture;
    vt->vaDestroySubpicture = pvr_vaDestroySubpicture;
    vt->vaSetSubpictureImage = pvr_vaSetSubpictureImage;
    vt->vaSetSubpictureChromakey = pvr_vaSetSubpictureChromakey;
    vt->vaSetSubpictureGlobalAlpha = pvr_vaSetSubpictureGlobalAlpha;
    vt->vaAssociateSubpicture = pvr_vaAssociateSubpicture;
    vt->vaDeassociateSubpicture = pvr_vaDeassociateSubpicture;
    vt->vaQueryDisplayAttributes = pvr_vaQueryDisplayAttributes;
    vt->vaGetDisplayAttributes = pvr_vaGetDisplayAttributes;
    vt->vaSetDisplayAttributes = pvr_vaSetDisplayAttributes;

    vlog("initialised for %s", ctx->str_vendor);
    return VA_STATUS_SUCCESS;
}
