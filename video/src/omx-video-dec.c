/*
 * omx-video-dec - small wrapper around the SPRD OpenMAX video decoders.
 *
 * See omx-video-dec.h for the API and encoders/README.md for the vendor
 * quirks this has to work around.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "OMX_Core.h"
#include "OMX_Component.h"
#include "OMX_Video.h"

#include "omx-video-dec.h"

#ifndef OMX_VERSION
#define OMX_VERSION_MAJOR    1
#define OMX_VERSION_MINOR    1
#define OMX_VERSION_REVISION 2
#define OMX_VERSION_STEP     0
#define OMX_VERSION ((OMX_VERSION_STEP << 24) | (OMX_VERSION_REVISION << 16) | \
                     (OMX_VERSION_MINOR << 8) | OMX_VERSION_MAJOR)
#endif

#define INIT_STRUCT(x) do { \
    memset(&(x), 0, sizeof(x)); \
    (x).nSize = sizeof(x); \
    (x).nVersion.nVersion = OMX_VERSION; \
} while (0)

typedef OMX_ERRORTYPE (*pfn_OMX_Init)(void);
typedef OMX_ERRORTYPE (*pfn_OMX_Deinit)(void);
typedef OMX_ERRORTYPE (*pfn_OMX_GetHandle)(OMX_HANDLETYPE *, OMX_STRING,
                                           OMX_PTR, OMX_CALLBACKTYPE *);
typedef OMX_ERRORTYPE (*pfn_OMX_FreeHandle)(OMX_HANDLETYPE);

#define MAX_BUF 16
#define OUTQ_LEN 64

/*
 * Replay log limits.  A port reconfiguration is detected on the first sequence
 * header, so in practice the log holds one or two pictures; the caps only stop
 * a long GOP on a large stream from growing without bound.
 */
#define PVD_GOP_MAX   64
#define PVD_GOP_BYTES (16u * 1024u * 1024u)

struct Pvd {
    OMX_HANDLETYPE comp;
    enum pvd_codec codec;
    int width, height;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    /* Guards buffer ownership against a concurrent port reconfiguration. */
    pthread_mutex_t state_lock;

    /* component entry points, cached from OMX_COMPONENTTYPE */
    OMX_ERRORTYPE (*GetParameter)(OMX_HANDLETYPE, OMX_INDEXTYPE, OMX_PTR);
    OMX_ERRORTYPE (*SetParameter)(OMX_HANDLETYPE, OMX_INDEXTYPE, OMX_PTR);
    OMX_ERRORTYPE (*GetConfig)(OMX_HANDLETYPE, OMX_INDEXTYPE, OMX_PTR);
    OMX_ERRORTYPE (*SendCommand)(OMX_HANDLETYPE, OMX_COMMANDTYPE, OMX_U32,
                                 OMX_PTR);
    OMX_ERRORTYPE (*AllocateBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **,
                                    OMX_U32, OMX_PTR, OMX_U32);
    OMX_ERRORTYPE (*UseBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **, OMX_U32,
                               OMX_PTR, OMX_U32, OMX_U8 *);
    OMX_ERRORTYPE (*FreeBuffer)(OMX_HANDLETYPE, OMX_U32,
                                OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*EmptyThisBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*FillThisBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE *);

    /* state flags, guarded by lock */
    int idle_done, exec_done, loaded_done;
    int error;
    unsigned error_code;
    int eos;
    int port_changed;
    int reconfig_lost;

    /* input buffers */
    OMX_BUFFERHEADERTYPE *in_buf[MAX_BUF];
    int n_in;
    OMX_BUFFERHEADERTYPE *in_free[MAX_BUF];
    /* One input buffer is held back from the pool so an end-of-stream marker
     * can always be queued.  A decoder with B-frames keeps input buffers until
     * it has emitted the pictures they carry, so during a flush the pool can
     * be empty and waiting for it would stall the flush itself. */
    int warmed;
    /* Set once the output port has been rebuilt for this stream.  The
     * component announces PortSettingsChanged more than once; the first
     * announcement needs the full Idle/Loaded cycle even when the geometry
     * already matches, later ones are spurious unless the geometry moved. */
    int port_ready;
    /* Bumped after every completed rebuild, so a caller can wait for one. */
    unsigned reconfig_gen;
    OMX_BUFFERHEADERTYPE *eos_buf;
    int eos_busy;
    /* Set while an end-of-stream marker is outstanding.  Two flushes racing
     * (a sync that gave up and the teardown) would otherwise both queue one,
     * and the second one carries a buffer the component already owns. */
    int draining;
    int n_in_free;
    OMX_U32 in_size;

    /* output buffers */
    OMX_BUFFERHEADERTYPE *out_buf[MAX_BUF];
    int n_out;
    OMX_U32 out_size;

    /* decoded pictures waiting to be collected */
    OMX_BUFFERHEADERTYPE *q[OUTQ_LEN];
    int qh, qt, qn;

    /* current output geometry */
    int stride, slice;
    int vis_w, vis_h, crop_x, crop_y;

    /* Parameter set NALs (SPS/PPS, VPS/SPS/PPS for HEVC) of the most recent
     * sequence, start codes included.  A component that has just been torn
     * down has none, and they do not always arrive in the same access unit as
     * the IDR, so they are kept separately. */
    uint8_t *params;
    size_t params_len;

    /* Access units from the most recent IDR onwards.  A port reconfiguration
     * tears the component down and discards everything in flight, so decoding
     * has to restart at a picture that stands on its own.  Replaying only the
     * picture that triggered the change - typically a P or B slice that
     * references pictures the decoder no longer has - makes it produce no
     * output at all. */
    struct pvd_au {
        uint8_t *data;
        size_t len;
        uint64_t ts;
    } gop[PVD_GOP_MAX];
    int n_gop;
    size_t gop_bytes;

    /* Access unit currently being handed over, recorded into the replay log at
     * the moment the component accepts it.  Recording before submission would
     * let a picture appear in the log and still be submitted afterwards, and
     * it would then be decoded twice. */
    struct {
        const void *data;
        size_t len;
        uint64_t ts;
        int armed;
    } rec;

    /* Set once an end-of-stream marker has been sent, until the component is
     * restarted. */
    int drained;
};

/* ---- process-wide libhybris / OMX bootstrap ---------------------------- */

static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_init_count;
static pfn_OMX_Init p_OMX_Init;
static pfn_OMX_Deinit p_OMX_Deinit;
static pfn_OMX_GetHandle p_OMX_GetHandle;
static pfn_OMX_FreeHandle p_OMX_FreeHandle;
static void *g_shim;
static void (*g_set_handler)(void *);
static void *g_post_sync;
static int g_patched_handler;
static int g_patched_post;

static int g_debug;

static void dbg(const char *fmt, ...)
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
    fprintf(stderr, "%s [%ld.%03ld] ", "omx-video-dec",
            (long)(now.tv_sec - start.tv_sec),
            (long)(now.tv_nsec / 1000000));
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static unsigned long find_lib_base(const char *name)
{
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512];
    unsigned long base = 0;
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, name) && strchr(line, '/')) {
            base = strtoul(line, NULL, 16);
            break;
        }
    }
    fclose(f);
    return base;
}

/* Widen SprdSimpleOMXComponent's new(56) handler allocation to 120 bytes so
 * Android 14's AHandler stores at +56..+68 stay inside the object. */
static int patch_handler_alloc(void)
{
    unsigned long base = find_lib_base("libstagefrighthw.so");
    unsigned long page, addr;
    unsigned short insn;

    if (!base)
        return -1;
    addr = base + 0xab82;
    page = addr & ~0xffful;
    if (mprotect((void *)page, 0x2000,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return -1;
    insn = *(volatile unsigned short *)addr;
    if (insn != 0x2038)          /* movs r0, #56 */
        return -1;
    *(volatile unsigned short *)addr = 0x2078;   /* movs r0, #120 */
    __builtin___clear_cache((char *)addr, (char *)addr + 2);
    return 0;
}

/* Redirect AMessage::post to a shim that calls onMessageReceived()
 * synchronously: the vendor looper path corrupts the handler mutex. */
static int patch_post_got(void *post_sync)
{
    unsigned long base = find_lib_base("libstagefrighthw.so");
    unsigned long addr, page;
    volatile unsigned int *slot;

    if (!base || !post_sync)
        return -1;
    addr = base + 0x10dbc;       /* .got.plt slot for AMessage::post */
    page = addr & ~0xffful;
    if (mprotect((void *)page, 0x1000, PROT_READ | PROT_WRITE) != 0)
        return -1;
    slot = (volatile unsigned int *)addr;
    *slot = (unsigned int)(unsigned long)post_sync;
    __builtin___clear_cache((char *)addr, (char *)addr + 4);
    return 0;
}

/*
 * Load libhybris, the vendor OMX core and the gbm shim once per process.
 * Returns 0 on success.  Must be called with g_init_lock held.
 */
static int global_init_locked(char *err, size_t errlen)
{
    void *hybris;
    void *(*h_open)(const char *, int);
    void *(*h_sym)(void *, const char *);

    if (g_init_count > 0) {
        g_init_count++;
        return 0;
    }

    g_debug = getenv("PVD_DEBUG") != NULL;

    hybris = dlopen("libhybris-common.so.1", RTLD_NOW);
    if (!hybris) {
        snprintf(err, errlen, "dlopen libhybris-common.so.1: %s", dlerror());
        return -1;
    }
    h_open = (void *(*)(const char *, int))dlsym(hybris, "hybris_dlopen");
    h_sym = (void *(*)(void *, const char *))dlsym(hybris, "hybris_dlsym");
    if (!h_open || !h_sym) {
        snprintf(err, errlen, "libhybris is missing hybris_dlopen/hybris_dlsym");
        return -1;
    }

    /* LP32 bionic: RTLD_GLOBAL == 0x2, RTLD_NODELETE == 0x1000. */
    g_shim = h_open("libgbm-shim.so", 0x2);
    if (!g_shim) {
        snprintf(err, errlen, "cannot load libgbm-shim.so");
        return -1;
    }
    {
        void *ui = h_open("libui.so", RTLD_NOW);
        void *real_lock4 = ui ? h_sym(ui,
            "_ZN7android19GraphicBufferMapper4lockEPK13native_handlejRKNS_4RectEPPv") : NULL;
        void *real_unlock2 = ui ? h_sym(ui,
            "_ZN7android19GraphicBufferMapper6unlockEPK13native_handlePNS_4base14unique_fd_implINS4_13DefaultCloserEEE") : NULL;
        void (*set_real)(void *, void *) =
            (void (*)(void *, void *))h_sym(g_shim, "gbm_shim_set_real");
        if (set_real)
            set_real(real_lock4, real_unlock2);
    }
    g_set_handler = (void (*)(void *))h_sym(g_shim, "omx_shim_set_handler");
    g_post_sync = h_sym(g_shim, "amessage_post_sync");

    {
        void *core = h_open("libsprd_omx_core.so", RTLD_NOW);
        if (!core) {
            snprintf(err, errlen, "cannot load libsprd_omx_core.so");
            return -1;
        }
        p_OMX_Init = (pfn_OMX_Init)h_sym(core, "OMX_Init");
        p_OMX_Deinit = (pfn_OMX_Deinit)h_sym(core, "OMX_Deinit");
        p_OMX_GetHandle = (pfn_OMX_GetHandle)h_sym(core, "OMX_GetHandle");
        p_OMX_FreeHandle = (pfn_OMX_FreeHandle)h_sym(core, "OMX_FreeHandle");
    }
    if (!p_OMX_Init || !p_OMX_GetHandle || !p_OMX_FreeHandle) {
        snprintf(err, errlen, "OMX core is missing its entry points");
        return -1;
    }

    {
        OMX_ERRORTYPE rc = p_OMX_Init();
        if (rc != OMX_ErrorNone) {
            snprintf(err, errlen, "OMX_Init failed (0x%x)", (unsigned)rc);
            return -1;
        }
    }

    /* Pin the vendor glue before the core loads it, then apply the handler
     * patch once; the codec libraries stay mapped (RTLD_NODELETE). */
    h_open("libstagefrighthw.so", RTLD_NOW | 0x1000);
    g_patched_handler = patch_handler_alloc() == 0;

    g_init_count = 1;
    return 0;
}

/* ---- codec table ------------------------------------------------------- */

typedef struct {
    const char *name;
    const char *component;
    const char *lib;
    OMX_VIDEO_CODINGTYPE coding;
} codec_def;

static const codec_def g_codecs[] = {
    { "h264",  "OMX.sprd.h264.decoder",  "libomx_avcdec_hw_sprd.so",
      OMX_VIDEO_CodingAVC },
    { "h265",  "OMX.sprd.hevc.decoder",  "libomx_hevcdec_hw_sprd.so",
      OMX_VIDEO_CodingHEVC },
    { "vp9",   "OMX.sprd.vp9.decoder",   "libomx_vp9dec_hw_sprd.so",
      OMX_VIDEO_CodingVP9 },
    { "mpeg4", "OMX.sprd.mpeg4.decoder", "libomx_m4vh263dec_hw_sprd.so",
      OMX_VIDEO_CodingMPEG4 },
    { "h263",  "OMX.sprd.h263.decoder",  "libomx_m4vh263dec_hw_sprd.so",
      OMX_VIDEO_CodingH263 },
};

const char *pvd_codec_name(enum pvd_codec codec)
{
    if (codec < 0 || codec >= (int)(sizeof(g_codecs) / sizeof(g_codecs[0])))
        return "unknown";
    return g_codecs[codec].name;
}

/* ---- callbacks --------------------------------------------------------- */

static OMX_ERRORTYPE cb_event(OMX_HANDLETYPE h, OMX_PTR app, OMX_EVENTTYPE e,
                              OMX_U32 d1, OMX_U32 d2, OMX_PTR p)
{
    Pvd *d = app;

    (void)h; (void)p;
    if (!d)
        return OMX_ErrorNone;

    dbg("event %d d1=%u d2=%u", (int)e, (unsigned)d1, (unsigned)d2);

    pthread_mutex_lock(&d->lock);
    switch (e) {
    case OMX_EventCmdComplete:
        if (d1 == OMX_CommandStateSet) {
            if (d2 == OMX_StateIdle) d->idle_done = 1;
            else if (d2 == OMX_StateExecuting) d->exec_done = 1;
            else if (d2 == OMX_StateLoaded) d->loaded_done = 1;
        }
        break;
    case OMX_EventPortSettingsChanged:
        if (d1 == 1)
            d->port_changed = 1;
        break;
    case OMX_EventBufferFlag:
        if (d2 & OMX_BUFFERFLAG_EOS) {
            d->eos = 1;
            d->draining = 0;
        }
        break;
    case OMX_EventError:
        d->error = 1;
        d->error_code = (unsigned)d1;
        break;
    default:
        break;
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE cb_empty_done(OMX_HANDLETYPE h, OMX_PTR app,
                                   OMX_BUFFERHEADERTYPE *buf)
{
    Pvd *d = app;
    (void)h;
    if (!d)
        return OMX_ErrorNone;
    pthread_mutex_lock(&d->lock);
    if (buf == d->eos_buf) {
        d->eos_busy = 0;
    } else if (d->n_in_free < MAX_BUF) {
        d->in_free[d->n_in_free++] = buf;
    }
    dbg("empty_done: %u bytes consumed, %d input buffers free",
        (unsigned)buf->nFilledLen, d->n_in_free);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE cb_fill_done(OMX_HANDLETYPE h, OMX_PTR app,
                                  OMX_BUFFERHEADERTYPE *buf)
{
    Pvd *d = app;
    (void)h;
    if (!d)
        return OMX_ErrorNone;
    pthread_mutex_lock(&d->lock);
    dbg("fill_done: %u bytes flags=0x%x ts=%llu", (unsigned)buf->nFilledLen,
        (unsigned)buf->nFlags, (unsigned long long)buf->nTimeStamp);
    if (buf->nFlags & OMX_BUFFERFLAG_EOS)
        d->eos = 1;
    if (d->qn < OUTQ_LEN) {
        d->q[d->qh] = buf;
        d->qh = (d->qh + 1) % OUTQ_LEN;
        d->qn++;
    } else {
        /* Queue full: drop the picture but keep the buffer cycling. */
        buf->nFilledLen = 0;
        d->FillThisBuffer(d->comp, buf);
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return OMX_ErrorNone;
}

static OMX_CALLBACKTYPE g_cbs = { cb_event, cb_empty_done, cb_fill_done };

/* ---- helpers ----------------------------------------------------------- */

static int wait_flag(Pvd *d, volatile int *flag, int ms)
{
    struct timespec ts;
    int ok = 0;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&d->lock);
    while (!*flag && !d->error) {
        if (pthread_cond_timedwait(&d->cond, &d->lock, &ts) != 0)
            break;
    }
    ok = *flag;
    pthread_mutex_unlock(&d->lock);
    return ok;
}

static int read_geometry(Pvd *d)
{
    OMX_PARAM_PORTDEFINITIONTYPE def;
    OMX_CONFIG_RECTTYPE crop;
    OMX_ERRORTYPE rc;

    INIT_STRUCT(def);
    def.nPortIndex = 1;
    rc = d->GetParameter(d->comp, OMX_IndexParamPortDefinition, &def);
    if (rc != OMX_ErrorNone) {
        dbg("GetParameter(output port) failed 0x%x", (unsigned)rc);
        return -1;
    }
    d->stride = (int)def.format.video.nStride;
    d->slice = (int)def.format.video.nSliceHeight;
    d->vis_w = (int)def.format.video.nFrameWidth;
    d->vis_h = (int)def.format.video.nFrameHeight;
    d->crop_x = 0;
    d->crop_y = 0;
    d->out_size = def.nBufferSize;

    INIT_STRUCT(crop);
    crop.nPortIndex = 1;
    rc = d->GetConfig(d->comp, OMX_IndexConfigCommonOutputCrop, &crop);
    if (rc == OMX_ErrorNone && crop.nWidth > 0 && crop.nHeight > 0) {
        d->crop_x = (int)crop.nLeft;
        d->crop_y = (int)crop.nTop;
        d->vis_w = (int)crop.nWidth;
        d->vis_h = (int)crop.nHeight;
    }

    dbg("output %dx%d crop (%d,%d) stride=%d slice=%d size=%u",
        d->vis_w, d->vis_h, d->crop_x, d->crop_y,
        d->stride, d->slice, (unsigned)d->out_size);
    return 0;
}

/*
 * Rebuild the component after OMX_EventPortSettingsChanged.
 *
 * The decoder fixes its output geometry when it parses the first sequence
 * header.  If that geometry does not match the buffers we handed it, it stops
 * consuming input entirely.  This component never completes
 * OMX_CommandPortDisable, so the documented "disable / free / enable /
 * allocate" sequence is unavailable; what it does support is the teardown used
 * at the end of playback: Idle, then Loaded, free everything, allocate again
 * in Loaded, and walk back up through Idle to Executing.
 *
 * Both ports must be empty for Loaded to complete, so the access unit that
 * triggered the change is resubmitted by the caller afterwards.
 */
static int reconfigure_output_locked(Pvd *d)
{
    dbg("reconfiguring the output port");
    OMX_PARAM_PORTDEFINITIONTYPE def;
    OMX_ERRORTYPE rc;
    OMX_U32 in_count, in_size, out_count, out_size;
    int i;

    dbg("output port changed: reconfiguring");

    d->idle_done = 0;
    rc = d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateIdle, NULL);
    if (rc != OMX_ErrorNone) {
        dbg("Idle for reconfig failed 0x%x", (unsigned)rc);
        return -1;
    }
    if (!wait_flag(d, &d->idle_done, 15000)) {
        dbg("Idle for reconfig timed out");
        return -1;
    }

    d->loaded_done = 0;
    rc = d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateLoaded, NULL);
    if (rc != OMX_ErrorNone) {
        dbg("Loaded for reconfig failed 0x%x", (unsigned)rc);
        return -1;
    }

    /* Every buffer is back after Idle; drop anything still queued. */
    pthread_mutex_lock(&d->lock);
    d->qh = d->qt = d->qn = 0;
    d->n_in_free = 0;
    pthread_mutex_unlock(&d->lock);

    for (i = 0; i < d->n_out; i++) {
        if (d->out_buf[i]) {
            d->FreeBuffer(d->comp, 1, d->out_buf[i]);
            d->out_buf[i] = NULL;
        }
    }
    d->n_out = 0;

    for (i = 0; i < d->n_in; i++) {
        if (d->in_buf[i]) {
            d->FreeBuffer(d->comp, 0, d->in_buf[i]);
            d->in_buf[i] = NULL;
        }
    }
    d->n_in = 0;

    if (!wait_flag(d, &d->loaded_done, 15000)) {
        dbg("Loaded for reconfig timed out");
        return -1;
    }

    /*
     * Loaded is only reached once every buffer has been handed back, so this
     * is the last point at which a picture can still turn up.  Flushing the
     * queue before the transition (above) was too early: anything the
     * component delivered in between stayed queued with a header that was
     * about to be freed, and after the rebuild it looked like a perfectly
     * good picture and was decoded a second time by the replay.
     */
    pthread_mutex_lock(&d->lock);
    d->qh = d->qt = d->qn = 0;
    d->n_in_free = 0;
    pthread_mutex_unlock(&d->lock);

    INIT_STRUCT(def);
    def.nPortIndex = 0;
    if (d->GetParameter(d->comp, OMX_IndexParamPortDefinition, &def) !=
        OMX_ErrorNone)
        return -1;
    in_count = def.nBufferCountActual;
    in_size = def.nBufferSize;

    INIT_STRUCT(def);
    def.nPortIndex = 1;
    if (d->GetParameter(d->comp, OMX_IndexParamPortDefinition, &def) !=
        OMX_ErrorNone)
        return -1;
    out_count = def.nBufferCountActual;
    out_size = def.nBufferSize;

    if (in_count > MAX_BUF) in_count = MAX_BUF;
    if (out_count > MAX_BUF) out_count = MAX_BUF;
    if (in_count < 2) in_count = 2;
    if (out_count < 2) out_count = 2;
    if (in_size < 4096) in_size = 4096;

    d->in_size = in_size;
    d->out_size = out_size;

    for (i = 0; i < (int)in_count; i++) {
        rc = d->AllocateBuffer(d->comp, &d->in_buf[i], 0, NULL, in_size);
        if (rc != OMX_ErrorNone) {
            uint8_t *mem = malloc(in_size);
            if (mem)
                rc = d->UseBuffer(d->comp, &d->in_buf[i], 0, NULL, in_size,
                                  mem);
        }
        if (rc != OMX_ErrorNone) {
            dbg("AllocateBuffer(input) after reconfig failed 0x%x",
                (unsigned)rc);
            return -1;
        }
        d->n_in++;
        d->in_free[d->n_in_free++] = d->in_buf[i];
    }
    if (d->n_in_free > 2)
        d->eos_buf = d->in_free[--d->n_in_free];
    d->eos_busy = 0;

    for (i = 0; i < (int)out_count; i++) {
        rc = d->AllocateBuffer(d->comp, &d->out_buf[i], 1, NULL, out_size);
        if (rc != OMX_ErrorNone) {
            dbg("AllocateBuffer(output) after reconfig failed 0x%x",
                (unsigned)rc);
            return -1;
        }
        d->n_out++;
    }

    d->idle_done = 0;
    if (d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateIdle, NULL) !=
            OMX_ErrorNone ||
        !wait_flag(d, &d->idle_done, 15000)) {
        dbg("Idle after reconfig failed");
        return -1;
    }

    d->exec_done = 0;
    if (d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateExecuting,
                       NULL) != OMX_ErrorNone ||
        !wait_flag(d, &d->exec_done, 15000)) {
        dbg("Executing after reconfig failed");
        return -1;
    }

    read_geometry(d);

    for (i = 0; i < d->n_out; i++) {
        d->out_buf[i]->nFilledLen = 0;
        d->out_buf[i]->nOffset = 0;
        if (d->FillThisBuffer(d->comp, d->out_buf[i]) != OMX_ErrorNone) {
            dbg("FillThisBuffer after reconfig failed");
            return -1;
        }
    }

    dbg("reconfigured: %d in / %d out buffers, in=%u out=%u",
        d->n_in, d->n_out, (unsigned)in_size, (unsigned)out_size);
    pthread_mutex_lock(&d->lock);
    d->reconfig_gen++;
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static void gop_clear(Pvd *d);

/* ---- open / close ------------------------------------------------------ */

Pvd *pvd_open(enum pvd_codec codec, int width, int height,
              char *err, size_t errlen)
{
    Pvd *d = NULL;
    const codec_def *cd;
    OMX_PARAM_PORTDEFINITIONTYPE def;
    OMX_VIDEO_PARAM_PORTFORMATTYPE fmt;
    OMX_ERRORTYPE rc;
    OMX_U32 in_count, out_count;
    int i;

    if (!err) {
        static char dummy[128];
        err = dummy;
        errlen = sizeof(dummy);
    }
    if (codec < 0 || codec >= (int)(sizeof(g_codecs) / sizeof(g_codecs[0]))) {
        snprintf(err, errlen, "unknown codec %d", (int)codec);
        return NULL;
    }
    cd = &g_codecs[codec];

    d = calloc(1, sizeof(*d));
    if (!d) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    d->codec = codec;
    d->width = width;
    d->height = height;
    pthread_mutex_init(&d->lock, NULL);
    pthread_mutex_init(&d->state_lock, NULL);
    pthread_cond_init(&d->cond, NULL);

    pthread_mutex_lock(&g_init_lock);
    if (global_init_locked(err, errlen) != 0) {
        pthread_mutex_unlock(&g_init_lock);
        goto fail;
    }
    pthread_mutex_unlock(&g_init_lock);

    rc = p_OMX_GetHandle(&d->comp, (OMX_STRING)cd->component, d, &g_cbs);
    if (rc != OMX_ErrorNone || !d->comp) {
        snprintf(err, errlen, "OMX_GetHandle(%s) failed (0x%x)",
                 cd->component, (unsigned)rc);
        goto fail_no_comp;
    }

    {
        OMX_COMPONENTTYPE *ct = (OMX_COMPONENTTYPE *)d->comp;
        d->GetParameter = ct->GetParameter;
        d->SetParameter = ct->SetParameter;
        d->GetConfig = ct->GetConfig;
        d->SendCommand = ct->SendCommand;
        d->AllocateBuffer = ct->AllocateBuffer;
        d->UseBuffer = ct->UseBuffer;
        d->FreeBuffer = ct->FreeBuffer;
        d->EmptyThisBuffer = ct->EmptyThisBuffer;
        d->FillThisBuffer = ct->FillThisBuffer;
    }

    /* Both patches are process-global; re-applying them is harmless and the
     * handler pointer has to be refreshed for every component instance. */
    {
        void *priv = ((OMX_COMPONENTTYPE *)d->comp)->pComponentPrivate;
        void *handler = priv ? *(void **)((char *)priv + 100) : NULL;

        if (!handler) {
            snprintf(err, errlen, "component has no AHandler");
            goto fail_handle;
        }
        if (g_set_handler)
            g_set_handler(handler);
        if (!g_patched_post) {
            g_patched_post = patch_post_got(g_post_sync) == 0;
            if (!g_patched_post)
                dbg("warning: AMessage::post patch failed");
        }
        if (!g_patched_handler)
            dbg("warning: handler allocation patch failed");
    }

    /* Input port: compressed stream. */
    INIT_STRUCT(fmt);
    fmt.nPortIndex = 0;
    fmt.eCompressionFormat = cd->coding;
    fmt.eColorFormat = OMX_COLOR_FormatUnused;
    rc = d->SetParameter(d->comp, OMX_IndexParamVideoPortFormat, &fmt);
    if (rc != OMX_ErrorNone) {
        snprintf(err, errlen, "SetParameter(input format) failed (0x%x)",
                 (unsigned)rc);
        goto fail_handle;
    }

    /* Output port: NV12.  The component picks the geometry from the stream. */
    INIT_STRUCT(fmt);
    fmt.nPortIndex = 1;
    fmt.eCompressionFormat = OMX_VIDEO_CodingUnused;
    fmt.eColorFormat = OMX_COLOR_FormatYUV420SemiPlanar;
    rc = d->SetParameter(d->comp, OMX_IndexParamVideoPortFormat, &fmt);
    if (rc != OMX_ErrorNone) {
        snprintf(err, errlen, "SetParameter(output NV12) failed (0x%x)",
                 (unsigned)rc);
        goto fail_handle;
    }

    INIT_STRUCT(def);
    def.nPortIndex = 0;
    rc = d->GetParameter(d->comp, OMX_IndexParamPortDefinition, &def);
    if (rc != OMX_ErrorNone) {
        snprintf(err, errlen, "GetParameter(input port) failed (0x%x)",
                 (unsigned)rc);
        goto fail_handle;
    }
    in_count = def.nBufferCountActual;
    d->in_size = def.nBufferSize;
    if (in_count > MAX_BUF) in_count = MAX_BUF;
    if (in_count < 2) in_count = 2;
    if (d->in_size < 4096) d->in_size = 4096;

    /*
     * Tell the component the real geometry before any buffer is allocated.
     *
     * Left to itself the component announces a small placeholder port and then
     * raises PortSettingsChanged once it has parsed the sequence header.  That
     * costs a full teardown of the output port, discards the access units that
     * were already in flight and forces them to be replayed, which duplicates
     * pictures.  Sizing the port up front makes the common case a straight
     * 1:1 stream with no replay at all.
     */
    if (getenv("PVD_PRESIZE") && width > 0 && height > 0) {
        INIT_STRUCT(def);
        def.nPortIndex = 1;
        if (d->GetParameter(d->comp, OMX_IndexParamPortDefinition,
                            &def) == OMX_ErrorNone) {
            def.format.video.nFrameWidth = (OMX_U32)width;
            def.format.video.nFrameHeight = (OMX_U32)height;
            def.format.video.nStride = (OMX_U32)width;
            def.format.video.nSliceHeight = (OMX_U32)height;
            def.nBufferSize = (OMX_U32)(width * height * 3 / 2);
            if (d->SetParameter(d->comp, OMX_IndexParamPortDefinition,
                                &def) != OMX_ErrorNone)
                dbg("presize: component refused %dx%d", width, height);
            else
                dbg("presize: output port set to %dx%d, %u bytes per buffer",
                    width, height, (unsigned)def.nBufferSize);
        }
    }

    INIT_STRUCT(def);
    def.nPortIndex = 1;
    rc = d->GetParameter(d->comp, OMX_IndexParamPortDefinition, &def);
    if (rc != OMX_ErrorNone) {
        snprintf(err, errlen, "GetParameter(output port) failed (0x%x)",
                 (unsigned)rc);
        goto fail_handle;
    }
    dbg("output port offers %ux%u stride=%u slice=%u size=%u",
        (unsigned)def.format.video.nFrameWidth,
        (unsigned)def.format.video.nFrameHeight,
        (unsigned)def.format.video.nStride,
        (unsigned)def.format.video.nSliceHeight,
        (unsigned)def.nBufferSize);

    out_count = def.nBufferCountActual;
    d->out_size = def.nBufferSize;
    if (out_count > MAX_BUF) out_count = MAX_BUF;
    if (out_count < 2) out_count = 2;

    for (i = 0; i < (int)in_count; i++) {
        rc = d->AllocateBuffer(d->comp, &d->in_buf[i], 0, NULL, d->in_size);
        if (rc != OMX_ErrorNone) {
            uint8_t *mem = malloc(d->in_size);
            if (mem)
                rc = d->UseBuffer(d->comp, &d->in_buf[i], 0, NULL,
                                  d->in_size, mem);
        }
        if (rc != OMX_ErrorNone) {
            snprintf(err, errlen, "AllocateBuffer(input) failed (0x%x)",
                     (unsigned)rc);
            goto fail_handle;
        }
        d->n_in++;
        d->in_free[d->n_in_free++] = d->in_buf[i];
    }
    if (d->n_in_free > 2)
        d->eos_buf = d->in_free[--d->n_in_free];

    for (i = 0; i < (int)out_count; i++) {
        rc = d->AllocateBuffer(d->comp, &d->out_buf[i], 1, NULL, d->out_size);
        if (rc != OMX_ErrorNone) {
            snprintf(err, errlen, "AllocateBuffer(output) failed (0x%x)",
                     (unsigned)rc);
            goto fail_handle;
        }
        d->n_out++;
    }

    rc = d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateIdle, NULL);
    if (rc != OMX_ErrorNone) {
        snprintf(err, errlen, "SendCommand(Idle) failed (0x%x)", (unsigned)rc);
        goto fail_handle;
    }
    if (!wait_flag(d, &d->idle_done, 15000)) {
        snprintf(err, errlen, "Idle transition timed out (error=%d)", d->error);
        goto fail_handle;
    }

    rc = d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateExecuting, NULL);
    if (rc != OMX_ErrorNone) {
        snprintf(err, errlen, "SendCommand(Executing) failed (0x%x)",
                 (unsigned)rc);
        goto fail_handle;
    }
    if (!wait_flag(d, &d->exec_done, 15000)) {
        snprintf(err, errlen, "Executing transition timed out (error=%d)",
                 d->error);
        goto fail_handle;
    }

    read_geometry(d);

    for (i = 0; i < d->n_out; i++) {
        d->out_buf[i]->nFilledLen = 0;
        d->out_buf[i]->nOffset = 0;
        rc = d->FillThisBuffer(d->comp, d->out_buf[i]);
        if (rc != OMX_ErrorNone) {
            snprintf(err, errlen, "initial FillThisBuffer failed (0x%x)",
                     (unsigned)rc);
            goto fail_handle;
        }
    }

    dbg("opened %s: %d in / %d out buffers, in=%u out=%u",
        cd->name, d->n_in, d->n_out, (unsigned)d->in_size,
        (unsigned)d->out_size);
    return d;

fail_handle:
    /* Best effort teardown; the handle is unusable either way. */
    d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateIdle, NULL);
    wait_flag(d, &d->idle_done, 3000);
    for (i = 0; i < d->n_out; i++)
        if (d->out_buf[i])
            d->FreeBuffer(d->comp, 1, d->out_buf[i]);
    for (i = 0; i < d->n_in; i++)
        if (d->in_buf[i])
            d->FreeBuffer(d->comp, 0, d->in_buf[i]);
    p_OMX_FreeHandle(d->comp);
fail_no_comp:
    pthread_mutex_lock(&g_init_lock);
    if (--g_init_count == 0 && p_OMX_Deinit)
        p_OMX_Deinit();
    pthread_mutex_unlock(&g_init_lock);
fail:
    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->state_lock);
    pthread_mutex_destroy(&d->lock);
    free(d);
    return NULL;
}

void pvd_close(Pvd *d)
{
    int i;

    if (!d)
        return;

    if (d->comp) {
        d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateIdle, NULL);
        wait_flag(d, &d->idle_done, 5000);

        for (i = 0; i < d->n_out; i++)
            if (d->out_buf[i]) {
                d->FreeBuffer(d->comp, 1, d->out_buf[i]);
                d->out_buf[i] = NULL;
            }
        for (i = 0; i < d->n_in; i++)
            if (d->in_buf[i]) {
                d->FreeBuffer(d->comp, 0, d->in_buf[i]);
                d->in_buf[i] = NULL;
            }

        /* The component only reaches Loaded once every buffer is freed. */
        d->SendCommand(d->comp, OMX_CommandStateSet, OMX_StateLoaded, NULL);
        wait_flag(d, &d->loaded_done, 5000);

        p_OMX_FreeHandle(d->comp);
    }

    pthread_mutex_lock(&g_init_lock);
    if (g_init_count > 0 && --g_init_count == 0 && p_OMX_Deinit)
        p_OMX_Deinit();
    pthread_mutex_unlock(&g_init_lock);

    gop_clear(d);
    free(d->params);
    pthread_cond_destroy(&d->cond);
    pthread_mutex_destroy(&d->state_lock);
    pthread_mutex_destroy(&d->lock);
    free(d);
}

/* ---- submit / dequeue -------------------------------------------------- */

/* Offset of the next Annex B start code at or after `from`, or len. */
static size_t next_start_code(const uint8_t *p, size_t len, size_t from)
{
    size_t i;

    for (i = from; i + 3 <= len; i++) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)
            return i;
    }
    return len;
}

/* NAL unit type of the NAL whose start code is at p[sc]. */
static int nal_type(const Pvd *d, const uint8_t *p, size_t len, size_t sc)
{
    if (sc + 3 >= len)
        return -1;
    /* HEVC has a two-byte header whose first byte carries the type in its top
     * six bits; H.264 uses the low five bits of a one-byte header. */
    if (d->codec == PVD_HEVC)
        return (p[sc + 3] >> 1) & 0x3f;
    return p[sc + 3] & 0x1f;
}

/* NALs that describe the sequence rather than carry a picture. */
static int nal_is_param_set(const Pvd *d, int t)
{
    if (d->codec == PVD_HEVC)
        return t == 32 || t == 33 || t == 34;   /* VPS, SPS, PPS */
    return t == 7 || t == 8;                    /* SPS, PPS */
}

/* NALs a decoder can start on with no earlier picture. */
static int nal_is_idr(const Pvd *d, int t)
{
    if (d->codec == PVD_HEVC)
        return t == 19 || t == 20;              /* IDR_W_RADL, IDR_N_LP */
    return t == 5;                              /* IDR slice */
}

/* ---- replay log -------------------------------------------------------- */

static void gop_clear(Pvd *d)
{
    int i;

    for (i = 0; i < d->n_gop; i++) {
        free(d->gop[i].data);
        d->gop[i].data = NULL;
        d->gop[i].len = 0;
    }
    d->n_gop = 0;
    d->gop_bytes = 0;
}

/*
 * Remember an access unit so it can be replayed after a reconfiguration.
 *
 * The log is anchored at the most recent IDR, and the parameter sets are kept
 * separately: a decoder that has just been torn down has no sequence header,
 * and the sets do not always arrive in the same access unit as the IDR.  A log
 * anchored at anything else - for instance at every SPS, which is what the
 * VA-API driver emits in front of every access unit - degenerates to a single
 * non-IDR slice that the decoder cannot use, and it then produces no output.
 */
static void gop_record(Pvd *d, const void *data, size_t len, uint64_t ts)
{
    const uint8_t *p = data;
    size_t off = 0;
    int has_idr = 0, has_params = 0;

    if (d->codec != PVD_H264 && d->codec != PVD_HEVC)
        return;

    while (off < len) {
        size_t sc = next_start_code(p, len, off);
        size_t end;
        int t;

        if (sc >= len)
            break;
        end = next_start_code(p, len, sc + 3);
        if (end <= sc)
            end = len;
        t = nal_type(d, p, len, sc);
        if (nal_is_param_set(d, t))
            has_params = 1;
        else if (nal_is_idr(d, t))
            has_idr = 1;
        off = end;
    }

    if (has_params) {
        uint8_t *g = malloc(len);
        if (g) {
            size_t n = 0;

            off = 0;
            while (off < len) {
                size_t sc = next_start_code(p, len, off);
                size_t end;
                int t;

                if (sc >= len)
                    break;
                end = next_start_code(p, len, sc + 3);
                if (end <= sc)
                    end = len;
                t = nal_type(d, p, len, sc);
                if (nal_is_param_set(d, t)) {
                    memcpy(g + n, p + sc, end - sc);
                    n += end - sc;
                }
                off = end;
            }
            free(d->params);
            d->params = g;
            d->params_len = n;
        }
    }

    if (has_idr)
        gop_clear(d);
    if (d->n_gop >= PVD_GOP_MAX || d->gop_bytes + len > PVD_GOP_BYTES)
        return;

    d->gop[d->n_gop].data = malloc(len);
    if (!d->gop[d->n_gop].data)
        return;
    memcpy(d->gop[d->n_gop].data, data, len);
    d->gop[d->n_gop].len = len;
    d->gop[d->n_gop].ts = ts;
    d->n_gop++;
    d->gop_bytes += len;
}

/* ---- input buffers ----------------------------------------------------- */

/* Pop a free input buffer; d->lock must be held. */
static int take_buffer(Pvd *d, OMX_BUFFERHEADERTYPE **out)
{
    if (d->error || d->n_in_free == 0)
        return -1;
    *out = d->in_free[--d->n_in_free];
    return 0;
}

/* Return a buffer to the free list; d->lock must be held. */
static void give_back(Pvd *d, OMX_BUFFERHEADERTYPE *b)
{
    if (d->n_in_free < MAX_BUF)
        d->in_free[d->n_in_free++] = b;
    pthread_cond_broadcast(&d->cond);
}

/* Fill a buffer and hand it to the component. */
static int hand_off(Pvd *d, OMX_BUFFERHEADERTYPE *b, const void *data,
                    size_t len, uint64_t ts)
{
    memcpy(b->pBuffer, data, len);
    b->nFilledLen = (OMX_U32)len;
    b->nOffset = 0;
    b->nFlags = 0;
    b->nTimeStamp = (OMX_U64)ts;

    if (d->EmptyThisBuffer(d->comp, b) != OMX_ErrorNone) {
        pthread_mutex_lock(&d->lock);
        give_back(d, b);
        pthread_mutex_unlock(&d->lock);
        dbg("EmptyThisBuffer failed");
        return -1;
    }

    /* The access unit enters the replay log only once the component has taken
     * it, and while state_lock is still held, so a reconfiguration can never
     * see a picture that is still about to be submitted. */
    if (d->rec.armed) {
        d->rec.armed = 0;
        gop_record(d, d->rec.data, d->rec.len, d->rec.ts);
    }
    return 0;
}

/*
 * Queue one buffer from a client thread.
 *
 * state_lock is held while the buffer is filled and handed over, so a port
 * reconfiguration cannot free it underneath us.  It is *not* held while
 * waiting for a free buffer: the teardown itself is what returns buffers, so
 * waiting under the lock would deadlock against it.
 */
static int submit_one(Pvd *d, const void *data, size_t len, uint64_t ts)
{
    OMX_BUFFERHEADERTYPE *b;
    struct timespec deadline;

    if (len == 0)
        return 0;
    if (len > d->in_size) {
        dbg("buffer of %zu bytes does not fit in %u", len,
            (unsigned)d->in_size);
        return -1;
    }

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 30;

    for (;;) {
        int failed;

        pthread_mutex_lock(&d->state_lock);
        pthread_mutex_lock(&d->lock);
        if (take_buffer(d, &b) == 0) {
            pthread_mutex_unlock(&d->lock);
            break;                      /* state_lock still held */
        }
        failed = d->error;
        pthread_mutex_unlock(&d->lock);
        pthread_mutex_unlock(&d->state_lock);
        if (failed)
            return -1;

        pthread_mutex_lock(&d->lock);
        if (d->n_in_free == 0 && !d->error &&
            pthread_cond_timedwait(&d->cond, &d->lock, &deadline) != 0) {
            pthread_mutex_unlock(&d->lock);
            dbg("timed out waiting for an input buffer");
            return -1;
        }
        pthread_mutex_unlock(&d->lock);
    }

    {
        int rc = hand_off(d, b, data, len, ts);
        pthread_mutex_unlock(&d->state_lock);
        return rc;
    }
}

/*
 * Queue one buffer during a replay, with state_lock already held.
 *
 * Waiting here is safe: the teardown has finished, and the buffers come back
 * from the component's own threads rather than from anything the caller has
 * to do.
 */
static int submit_one_locked(Pvd *d, const void *data, size_t len, uint64_t ts)
{
    OMX_BUFFERHEADERTYPE *b;
    struct timespec deadline;

    if (len == 0)
        return 0;
    if (len > d->in_size) {
        dbg("replay: buffer of %zu bytes does not fit in %u", len,
            (unsigned)d->in_size);
        return -1;
    }

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 30;

    pthread_mutex_lock(&d->lock);
    while (take_buffer(d, &b) != 0) {
        if (d->error ||
            pthread_cond_timedwait(&d->cond, &d->lock, &deadline) != 0) {
            pthread_mutex_unlock(&d->lock);
            dbg("replay: timed out waiting for an input buffer");
            return -1;
        }
    }
    pthread_mutex_unlock(&d->lock);

    return hand_off(d, b, data, len, ts);
}

/*
 * Submit one access unit.
 *
 * H.264 and HEVC are handed to the component one NAL unit per buffer, which is
 * what the vendor decoder expects and what Android's stagefright does.  A
 * buffer holding several NAL units works for small pictures but makes the
 * component stall without consuming anything once the resolution grows, so the
 * split happens here rather than in the caller.  Every NAL of the access unit
 * carries the same timestamp, so whichever one the component echoes back
 * identifies the picture.
 *
 * VP9 has no start codes: a slice buffer is already one whole compressed
 * frame and is passed through untouched.
 */
/*
 * Copy just the parameter sets out of an access unit.  Feeding those to the
 * component on their own makes it parse the sequence header and announce the
 * real output geometry while no picture is in flight, so the port can be
 * resized before the first frame is handed over.
 */
static uint8_t *collect_param_sets(const Pvd *d, const void *data, size_t len,
                                   size_t *out_len)
{
    const uint8_t *p = data;
    uint8_t *out;
    size_t off = 0, n = 0;

    *out_len = 0;
    if (d->codec != PVD_H264 && d->codec != PVD_HEVC)
        return NULL;

    out = malloc(len);
    if (!out)
        return NULL;

    while (off < len) {
        size_t sc = next_start_code(p, len, off);
        size_t end;
        int t;

        if (sc >= len)
            break;
        end = next_start_code(p, len, sc + 3);
        if (end <= sc)
            end = len;
        t = nal_type(d, p, len, sc);
        if (nal_is_param_set(d, t)) {
            memcpy(out + n, p + sc, end - sc);
            n += end - sc;
        }
        off = end;
    }

    if (n == 0) {
        free(out);
        return NULL;
    }
    *out_len = n;
    return out;
}

/* Wait up to timeout_ms for the component to ask for a port change.  The
 * flag is left in place: the pump thread is the one that rebuilds the port. */
static int await_port_change(Pvd *d, int timeout_ms)
{
    struct timespec ts;
    int changed;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&d->lock);
    while (!d->port_changed && !d->error) {
        if (pthread_cond_timedwait(&d->cond, &d->lock, &ts) != 0)
            break;
    }
    changed = d->port_changed;
    pthread_mutex_unlock(&d->lock);
    return changed;
}

/* Wait for the pump to finish rebuilding the port, so the access unit that
 * follows is handed to a decoder whose buffers already fit it. */
static void await_geometry(Pvd *d, unsigned gen, int timeout_ms)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&d->lock);
    while (!d->error && (d->port_changed || d->reconfig_gen == gen)) {
        if (pthread_cond_timedwait(&d->cond, &d->lock, &ts) != 0)
            break;
    }
    pthread_mutex_unlock(&d->lock);
}

static int submit_au(Pvd *d, const void *data, size_t len, uint64_t ts,
                     int (*one)(Pvd *, const void *, size_t, uint64_t))
{
    const uint8_t *p = data;
    size_t off = 0;

    if (d->codec != PVD_H264 && d->codec != PVD_HEVC)
        return one(d, data, len, ts);

    while (off < len) {
        size_t sc = next_start_code(p, len, off);
        size_t end;

        if (sc >= len)
            break;
        /* The component expects each buffer to begin with the start code
         * itself, so the NAL is copied from the code, not after it. */
        end = next_start_code(p, len, sc + 3);
        if (end > sc && one(d, p + sc, end - sc, ts) != 0)
            return -1;
        off = end;
    }
    return 0;
}

int pvd_submit(Pvd *d, const void *data, size_t len, uint64_t ts)
{
    int rc;

    if (!d || !d->comp)
        return -1;

    /*
     * Settle the output geometry before the first picture.  Handing the
     * component the sequence header on its own makes it raise
     * PortSettingsChanged with nothing decoded yet, so the port can be
     * rebuilt without discarding or duplicating an access unit.
     */
    if (!d->warmed) {
        size_t ps_len = 0;
        uint8_t *ps = collect_param_sets(d, data, len, &ps_len);

        d->warmed = 1;
        if (ps) {
            unsigned gen;

            pthread_mutex_lock(&d->lock);
            gen = d->reconfig_gen;
            pthread_mutex_unlock(&d->lock);

            submit_au(d, ps, ps_len, 0, submit_one);
            free(ps);

            if (await_port_change(d, 300)) {
                await_geometry(d, gen, 3000);
                dbg("geometry settled before the first picture (%u bytes)",
                    (unsigned)d->out_size);
            }
        }
    }

    d->rec.data = data;
    d->rec.len = len;
    d->rec.ts = ts;
    d->rec.armed = 1;

    rc = submit_au(d, data, len, ts, submit_one);

    d->rec.armed = 0;
    return rc;
}

/* Replay the parameter sets and everything since the last IDR; state_lock is
 * held. */
static int replay_gop(Pvd *d)
{
    int i;

    if (d->n_gop == 0)
        return 0;

    dbg("replaying %d access unit(s) from the last IDR", d->n_gop);

    if (d->params_len > 0 &&
        submit_au(d, d->params, d->params_len, d->gop[0].ts,
                  submit_one_locked) != 0) {
        dbg("replay: parameter sets failed");
        return -1;
    }

    for (i = 0; i < d->n_gop; i++) {
        if (submit_au(d, d->gop[i].data, d->gop[i].len, d->gop[i].ts,
                      submit_one_locked) != 0) {
            dbg("replay failed at access unit %d", i);
            return -1;
        }
    }
    return 0;
}

int pvd_drain(Pvd *d)
{
    OMX_BUFFERHEADERTYPE *b;
    struct timespec deadline;

    if (!d || !d->comp)
        return -1;

    pthread_mutex_lock(&d->lock);
    if (d->draining) {
        pthread_mutex_unlock(&d->lock);
        dbg("drain: a flush is already in flight");
        return 0;
    }
    d->draining = 1;
    pthread_mutex_unlock(&d->lock);

    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;

    /*
     * Use the buffer held back for this purpose.  The decoder keeps input
     * buffers until it has emitted the pictures they carry, so at the moment
     * of a flush the pool may be empty; waiting for it would stall the very
     * flush that returns them.
     */
    pthread_mutex_lock(&d->lock);
    if (d->eos_buf && !d->eos_busy) {
        b = d->eos_buf;
        d->eos_busy = 1;
        pthread_mutex_unlock(&d->lock);
        dbg("drain: using the reserved input buffer");
    } else {
        pthread_mutex_unlock(&d->lock);
        dbg("drain: reserved buffer busy, waiting for the pool");

        /* Fall back to the pool, waiting without state_lock: the buffers come
         * back from the component, and a reconfiguration that needs the lock
         * would otherwise be stuck behind this wait. */
        for (;;) {
            int failed;

            pthread_mutex_lock(&d->lock);
            if (take_buffer(d, &b) == 0) {
                pthread_mutex_unlock(&d->lock);
                break;
            }
            failed = d->error;
            pthread_mutex_unlock(&d->lock);
            if (failed) {
                dbg("drain: no input buffer available");
                d->draining = 0;
                return -1;
            }

            pthread_mutex_lock(&d->lock);
            if (d->n_in_free == 0 && !d->error &&
                pthread_cond_timedwait(&d->cond, &d->lock, &deadline) != 0) {
                pthread_mutex_unlock(&d->lock);
                dbg("drain: timed out waiting for an input buffer");
                d->draining = 0;
                return -1;
            }
            pthread_mutex_unlock(&d->lock);
        }
    }

    pthread_mutex_lock(&d->state_lock);

    b->nFilledLen = 0;
    b->nOffset = 0;
    b->nFlags = OMX_BUFFERFLAG_EOS;
    b->nTimeStamp = 0;

    if (d->EmptyThisBuffer(d->comp, b) != OMX_ErrorNone) {
        pthread_mutex_lock(&d->lock);
        give_back(d, b);
        pthread_mutex_unlock(&d->lock);
        pthread_mutex_unlock(&d->state_lock);
        dbg("drain: EmptyThisBuffer failed");
        d->draining = 0;
        return -1;
    }
    pthread_mutex_unlock(&d->state_lock);

    d->drained = 1;
    dbg("drain: end-of-stream marker sent");
    return 0;
}

int pvd_restart(Pvd *d)
{
    int rc;

    if (!d || !d->comp)
        return -1;
    if (!d->drained)
        return 0;

    pthread_mutex_lock(&d->state_lock);
    rc = reconfigure_output_locked(d);
    if (rc == 0) {
        d->port_ready = 1;
        rc = replay_gop(d);
    }
    if (rc == 0) {
        d->drained = 0;
        d->draining = 0;
    }
    pthread_mutex_unlock(&d->state_lock);

    if (rc != 0)
        dbg("restart after drain failed");
    return rc;
}

int pvd_wait(Pvd *d, int timeout_ms)
{
    struct timespec ts;

    if (!d || !d->comp)
        return -1;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    /* Only the wrapper's own lock is taken here, never the caller's decode
     * lock: the point is to let other threads in while the pump idles. */
    pthread_mutex_lock(&d->lock);
    if (d->qn == 0 && !d->error && !d->port_changed)
        pthread_cond_timedwait(&d->cond, &d->lock, &ts);
    pthread_mutex_unlock(&d->lock);
    return 0;
}

int pvd_dequeue(Pvd *d, PvdFrame *out, int timeout_ms)
{
    struct timespec ts;
    OMX_BUFFERHEADERTYPE *b = NULL;
    int port_changed;

    if (!d || !out)
        return -1;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&d->lock);
    while (d->qn == 0 && !d->error) {
        if (pthread_cond_timedwait(&d->cond, &d->lock, &ts) != 0)
            break;
    }
    while (d->qn > 0) {
        b = d->q[d->qt];
        d->qt = (d->qt + 1) % OUTQ_LEN;
        d->qn--;
        /* Buffers the decoder marks as metadata-only carry no picture. */
        if ((b->nFilledLen > 0) &&
            !(b->nFlags & OMX_BUFFERFLAG_DECODEONLY) &&
            !(b->nFlags & OMX_BUFFERFLAG_EXTRADATA))
            break;
        b->nFilledLen = 0;
        b->nOffset = 0;
        d->FillThisBuffer(d->comp, b);
        b = NULL;
    }
    port_changed = d->port_changed;
    if (port_changed)
        d->port_changed = 0;
    pthread_mutex_unlock(&d->lock);

    if (port_changed) {
        int rc, rebuilt = 0;

        dbg("port change: checking the geometry (was %ux%u/%u, ready=%d)",
            (unsigned)d->vis_w, (unsigned)d->vis_h, (unsigned)d->out_size,
            d->port_ready);

        /* The whole check-and-rebuild runs under state_lock, so no access unit
         * can slip in between deciding that the buffers are too small and
         * freeing them. */
        pthread_mutex_lock(&d->state_lock);
        {
            OMX_U32 old = d->out_size;
            int old_w = d->vis_w, old_h = d->vis_h;

            read_geometry(d);
            if (!d->port_ready || d->out_size != old ||
                d->vis_w != old_w || d->vis_h != old_h) {
                /* The buffers we hold are too small for the new geometry and
                 * the component will not produce anything until they are
                 * replaced.  Rebuild it, then replay from the sequence header
                 * so the pictures submitted around the change still come out
                 * and the client's surfaces complete. */
                rc = reconfigure_output_locked(d);
                if (rc == 0) {
                    d->port_ready = 1;
                    rc = replay_gop(d);
                }
                rebuilt = 1;
            } else {
                rc = 0;
            }
        }
        pthread_mutex_unlock(&d->state_lock);

        if (rc != 0) {
            dbg("reconfiguration failed; decoder is unusable");
            return -1;
        }

        dbg("port change handled (rebuilt=%d, now %ux%u/%u)", rebuilt,
            (unsigned)d->vis_w, (unsigned)d->vis_h, (unsigned)d->out_size);
        if (rebuilt) {
            /* The buffer popped above belonged to the old port and the
             * teardown has freed it, so neither its pixels nor its header can
             * be used any more.  The replay has regenerated its picture and
             * it will come round again. */
            return 0;
        }
    }

    if (!b)
        return d->error ? -1 : 0;

    out->data = (const uint8_t *)b->pBuffer + b->nOffset;
    out->len = b->nFilledLen;
    out->ts = (uint64_t)b->nTimeStamp;
    out->stride = d->stride;
    out->slice = d->slice;
    out->crop_x = d->crop_x;
    out->crop_y = d->crop_y;
    out->crop_w = d->vis_w;
    out->crop_h = d->vis_h;
    out->priv = b;
    return 1;
}

void pvd_release(Pvd *d, PvdFrame *f)
{
    OMX_BUFFERHEADERTYPE *b;

    if (!d || !f || !f->priv)
        return;
    b = f->priv;
    f->priv = NULL;

    b->nFilledLen = 0;
    b->nOffset = 0;
    b->nFlags = 0;
    if (d->FillThisBuffer(d->comp, b) != OMX_ErrorNone)
        dbg("FillThisBuffer failed");
}

int pvd_error(Pvd *d)
{
    return d ? d->error : -1;
}

int pvd_geometry(Pvd *d, int *stride, int *slice)
{
    if (!d)
        return -1;
    if (stride)
        *stride = d->stride;
    if (slice)
        *slice = d->slice;
    return 0;
}
