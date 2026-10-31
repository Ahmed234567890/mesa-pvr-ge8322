/*
 * va-probe - report what the pvr VA-API driver advertises.
 *
 * The chroot has no vainfo, and this stack is not a normal VA-API driver: it
 * is a VLD translator in front of the vendor OpenMAX decoder.  This prints the
 * same things vainfo does (vendor string, version, profiles and entry points)
 * so the verification matrix can assert that the driver is present, that it
 * opened, and that H.264 high-profile VLD is offered.
 *
 * Usage:  va-probe [display]
 * Exit:   0 when the driver opened, 1 otherwise.
 *
 * Build (inside the chroot, see ../phone/build-vaapi.sh):
 *   gcc -O2 -Wall -o bin/va-probe src/va-probe.c -lva
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xlib.h>
#include <va/va.h>

/*
 * The vendored header set under include/ is the subset the driver needs and
 * does not carry the display entry point, so it is declared here.  It takes an
 * Xlib Display, the same call ffmpeg makes for -vaapi_device :N.
 */
extern VADisplay vaGetDisplay(Display *dpy);

struct profile_name {
    VAProfile profile;
    const char *name;
};

static const struct profile_name g_profiles[] = {
    { VAProfileMPEG2Simple, "MPEG2Simple" },
    { VAProfileMPEG2Main, "MPEG2Main" },
    { VAProfileMPEG4Simple, "MPEG4Simple" },
    { VAProfileMPEG4AdvancedSimple, "MPEG4AdvancedSimple" },
    { VAProfileH264Main, "H264Main" },
    { VAProfileH264High, "H264High" },
    { VAProfileH264ConstrainedBaseline, "H264ConstrainedBaseline" },
    { VAProfileVC1Simple, "VC1Simple" },
    { VAProfileVC1Main, "VC1Main" },
    { VAProfileVC1Advanced, "VC1Advanced" },
    { VAProfileJPEGBaseline, "JPEGBaseline" },
    { VAProfileVP8Version0_3, "VP8Version0_3" },
    { VAProfileVP9Profile0, "VP9Profile0" },
    { VAProfileHEVCMain, "HEVCMain" },
    { VAProfileHEVCMain10, "HEVCMain10" },
};

static const char *entrypoint_name(VAEntrypoint e)
{
    switch (e) {
    case VAEntrypointVLD: return "VLD";
    case VAEntrypointIZZ: return "IZZ";
    case VAEntrypointIDCT: return "IDCT";
    case VAEntrypointMoComp: return "MoComp";
    case VAEntrypointDeblocking: return "Deblocking";
    case VAEntrypointEncSlice: return "EncSlice";
    case VAEntrypointEncPicture: return "EncPicture";
    case VAEntrypointEncSliceLP: return "EncSliceLP";
    case VAEntrypointVideoProc: return "VideoProc";
    case VAEntrypointFEI: return "FEI";
    default: return "?";
    }
}

int main(int argc, char **argv)
{
    const char *display_name = argc > 1 ? argv[1] : getenv("DISPLAY");
    Display *x11;
    VADisplay dpy;
    VAStatus st;
    int major = 0, minor = 0;
    const char *vendor;
    size_t i;
    int vld_h264 = 0;

    x11 = XOpenDisplay(display_name);
    if (!x11) {
        fprintf(stderr, "va-probe: cannot open display %s\n",
                display_name ? display_name : "(null)");
        return 1;
    }

    dpy = vaGetDisplay(x11);
    if (!dpy) {
        fprintf(stderr, "va-probe: vaGetDisplay(%s) failed\n",
                display_name ? display_name : "(null)");
        XCloseDisplay(x11);
        return 1;
    }

    fflush(stdout);
    st = vaInitialize(dpy, &major, &minor);
    if (st != VA_STATUS_SUCCESS) {
        fprintf(stderr, "va-probe: vaInitialize failed: %s (0x%x)\n",
                vaErrorStr(st), (unsigned)st);
        return 1;
    }

    vendor = vaQueryVendorString(dpy);
    printf("vainfo: VA-API version: %d.%d\n", major, minor);
    printf("vainfo: Driver vendor: %s\n", vendor ? vendor : "(none reported)");

    for (i = 0; i < sizeof(g_profiles) / sizeof(g_profiles[0]); i++) {
        VAProfile p = g_profiles[i].profile;
        VAEntrypoint eps[16];
        int n = 16, j;   /* in/out: the size of eps on the way in */

        if (vaQueryConfigEntrypoints(dpy, p, eps, &n) != VA_STATUS_SUCCESS ||
            n <= 0)
            continue;

        printf("%-24s :", g_profiles[i].name);
        for (j = 0; j < n; j++) {
            printf(" %s", entrypoint_name(eps[j]));
            if (p == VAProfileH264High && eps[j] == VAEntrypointVLD)
                vld_h264 = 1;
        }
        printf("\n");
    }

    vaTerminate(dpy);
    XCloseDisplay(x11);

    if (!vld_h264) {
        printf("va-probe: FAIL (H264High VLD is not offered)\n");
        return 1;
    }
    printf("va-probe: PASS (driver opened, H264High VLD offered)\n");
    return 0;
}
