/*
 * omx-lifecycle - regression probe for vendor OMX handle teardown.
 *
 * omx-dec and omx-enc deliberately skip OMX_FreeHandle(): unloading a vendor
 * codec used to abort inside libhybris's linker
 * (linker_tls.cpp: CHECK(mod.static_offset == SIZE_MAX)).  That is fatal for
 * anything that lives longer than one video, so libhybris carries
 * 0002-tolerate-static-tls-on-unload.patch and this tool locks the behaviour
 * in: it creates and frees a decoder handle several times in one process.
 *
 * Usage:
 *   omx-lifecycle [-c COMPONENT] [-n CYCLES]
 *
 * Defaults: OMX.sprd.h264.decoder, 3 cycles.  Prints one line per cycle and
 * "omx-lifecycle: OK (N cycles)" on success.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "OMX_Core.h"
#include "OMX_Component.h"
#include "OMX_Video.h"

typedef OMX_ERRORTYPE (*pfn_OMX_Init)(void);
typedef OMX_ERRORTYPE (*pfn_OMX_Deinit)(void);
typedef OMX_ERRORTYPE (*pfn_OMX_GetHandle)(OMX_HANDLETYPE *, OMX_STRING,
                                           OMX_PTR, OMX_CALLBACKTYPE *);
typedef OMX_ERRORTYPE (*pfn_OMX_FreeHandle)(OMX_HANDLETYPE);

static volatile int g_error = 0;

static OMX_ERRORTYPE cb_event(OMX_HANDLETYPE h, OMX_PTR p, OMX_EVENTTYPE e,
                              OMX_U32 d1, OMX_U32 d2, OMX_PTR d)
{
    (void)h; (void)p; (void)d; (void)d2;
    if (e == OMX_EventError) {
        fprintf(stderr, "omx-lifecycle: event error 0x%x\n", (unsigned)d1);
        g_error = 1;
    }
    return OMX_ErrorNone;
}
static OMX_ERRORTYPE cb_empty_done(OMX_HANDLETYPE h, OMX_PTR p,
                                   OMX_BUFFERHEADERTYPE *b)
{ (void)h; (void)p; (void)b; return OMX_ErrorNone; }
static OMX_ERRORTYPE cb_fill_done(OMX_HANDLETYPE h, OMX_PTR p,
                                  OMX_BUFFERHEADERTYPE *b)
{ (void)h; (void)p; (void)b; return OMX_ErrorNone; }

static OMX_CALLBACKTYPE g_cbs = { cb_event, cb_empty_done, cb_fill_done };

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

/* Same patch as omx-dec: widen SprdSimpleOMXComponent's new(56) handler
 * allocation so Android 14's AHandler stores at +56..+68 stay in bounds. */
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

int main(int argc, char **argv)
{
    const char *component = "OMX.sprd.h264.decoder";
    int cycles = 3;
    int opt;

    while ((opt = getopt(argc, argv, "c:n:h")) != -1) {
        switch (opt) {
        case 'c': component = optarg; break;
        case 'n': cycles = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-c COMPONENT] [-n CYCLES]\n", argv[0]);
            return 2;
        }
    }
    if (cycles <= 0) {
        fprintf(stderr, "omx-lifecycle: cycles must be positive\n");
        return 2;
    }

    void *hybris = dlopen("libhybris-common.so.1", RTLD_NOW);
    if (!hybris) {
        fprintf(stderr, "omx-lifecycle: dlopen libhybris failed: %s\n", dlerror());
        return 1;
    }
    void *(*h_open)(const char *, int) =
        (void *(*)(const char *, int))dlsym(hybris, "hybris_dlopen");
    void *(*h_sym)(void *, const char *) =
        (void *(*)(void *, const char *))dlsym(hybris, "hybris_dlsym");
    if (!h_open || !h_sym) {
        fprintf(stderr, "omx-lifecycle: missing libhybris symbols\n");
        return 1;
    }

    /* LP32 bionic: RTLD_GLOBAL == 0x2, RTLD_NODELETE == 0x1000. */
    void *shim = h_open("libgbm-shim.so", 0x2);
    void *ui = h_open("libui.so", RTLD_NOW);
    void *real_lock4 = ui ? h_sym(ui,
        "_ZN7android19GraphicBufferMapper4lockEPK13native_handlejRKNS_4RectEPPv") : NULL;
    void *real_unlock2 = ui ? h_sym(ui,
        "_ZN7android19GraphicBufferMapper6unlockEPK13native_handlePNS_4base14unique_fd_implINS4_13DefaultCloserEEE") : NULL;
    if (!shim) {
        fprintf(stderr, "omx-lifecycle: cannot load libgbm-shim.so\n");
        return 1;
    }

    void (*set_real)(void *, void *) = h_sym(shim, "gbm_shim_set_real");
    void (*set_handler)(void *) = h_sym(shim, "omx_shim_set_handler");
    void *post_sync = h_sym(shim, "amessage_post_sync");
    if (set_real)
        set_real(real_lock4, real_unlock2);

    void *core = h_open("libsprd_omx_core.so", RTLD_NOW);
    if (!core) {
        fprintf(stderr, "omx-lifecycle: cannot load libsprd_omx_core.so\n");
        return 1;
    }
    pfn_OMX_Init OMX_Init = (pfn_OMX_Init)h_sym(core, "OMX_Init");
    pfn_OMX_Deinit OMX_Deinit = (pfn_OMX_Deinit)h_sym(core, "OMX_Deinit");
    pfn_OMX_GetHandle OMX_GetHandle =
        (pfn_OMX_GetHandle)h_sym(core, "OMX_GetHandle");
    pfn_OMX_FreeHandle OMX_FreeHandle =
        (pfn_OMX_FreeHandle)h_sym(core, "OMX_FreeHandle");
    if (!OMX_Init || !OMX_GetHandle || !OMX_FreeHandle) {
        fprintf(stderr, "omx-lifecycle: missing OMX core symbols\n");
        return 1;
    }

    OMX_ERRORTYPE rc = OMX_Init();
    if (rc != OMX_ErrorNone) {
        fprintf(stderr, "omx-lifecycle: OMX_Init failed 0x%x\n", (unsigned)rc);
        return 1;
    }

    /* Pin the vendor glue so the patches survive the core's own load. */
    h_open("libstagefrighthw.so", RTLD_NOW | 0x1000);
    if (patch_handler_alloc() != 0) {
        fprintf(stderr, "omx-lifecycle: handler allocation patch failed\n");
        return 1;
    }

    int done = 0;
    for (int i = 0; i < cycles; i++) {
        OMX_HANDLETYPE comp = NULL;
        rc = OMX_GetHandle(&comp, (OMX_STRING)component, NULL, &g_cbs);
        if (rc != OMX_ErrorNone || !comp) {
            fprintf(stderr, "omx-lifecycle: cycle %d: OMX_GetHandle failed 0x%x\n",
                    i, (unsigned)rc);
            return 1;
        }

        void *priv = ((OMX_COMPONENTTYPE *)comp)->pComponentPrivate;
        void *handler = priv ? *(void **)((char *)priv + 100) : NULL;
        if (set_handler)
            set_handler(handler);
        if (patch_post_got(post_sync) != 0) {
            fprintf(stderr, "omx-lifecycle: cycle %d: AMessage::post patch failed\n", i);
            return 1;
        }

        rc = OMX_FreeHandle(comp);
        if (rc != OMX_ErrorNone) {
            fprintf(stderr, "omx-lifecycle: cycle %d: OMX_FreeHandle failed 0x%x\n",
                    i, (unsigned)rc);
            return 1;
        }
        if (g_error)
            return 1;
        done++;
        fprintf(stderr, "omx-lifecycle: cycle %d: %s ok\n", i, component);
    }

    if (OMX_Deinit)
        OMX_Deinit();
    printf("omx-lifecycle: OK (%d cycles)\n", done);
    return 0;
}
