/*
 * pvd-probe - exercise omx-video-dec without the VA-API layer.
 *
 * Decodes an Annex B elementary stream (H.264/HEVC) or an IVF file (VP9) and
 * writes raw NV12.  Two submission modes:
 *
 *   --nal   one NAL per input buffer, like encoders/omx-dec
 *   --au    one access unit (SPS/PPS/SEI + all slices of a picture) per
 *           buffer, which is what the VA-API driver does
 *
 * It also prints the timestamp the component echoes back, which is how the
 * VA-API driver maps a decoded picture to the surface the client asked for.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "omx-video-dec.h"

static int g_verbose;

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    uint8_t *buf = NULL;
    size_t cap = 0, n = 0;

    if (!fp) {
        fprintf(stderr, "pvd-probe: cannot open %s: %s\n", path,
                strerror(errno));
        return NULL;
    }
    for (;;) {
        size_t got;
        if (n == cap) {
            cap = cap ? cap * 2 : 65536;
            uint8_t *g = realloc(buf, cap);
            if (!g) {
                free(buf);
                fclose(fp);
                return NULL;
            }
            buf = g;
        }
        got = fread(buf + n, 1, cap - n, fp);
        if (got == 0)
            break;
        n += got;
    }
    fclose(fp);
    *len = n;
    return buf;
}

static void write_plane(FILE *fp, const uint8_t *base, int stride, int left,
                        int top, int w, int h)
{
    int y;
    for (y = 0; y < h; y++)
        fwrite(base + (size_t)(top + y) * stride + left, 1, (size_t)w, fp);
}

static void write_frame(FILE *fp, const PvdFrame *f, int surf_w, int surf_h)
{
    const uint8_t *y = f->data;
    const uint8_t *uv = f->data + (size_t)f->stride * f->slice;
    int left = f->crop_x, top = f->crop_y;
    int w = f->crop_w, h = f->crop_h;

    if (w <= 0 || h <= 0) {
        w = surf_w;
        h = surf_h;
    }
    if (surf_w > 0 && left + w > surf_w) w = surf_w - left;
    if (surf_h > 0 && top + h > surf_h) h = surf_h - top;
    if (w <= 0 || h <= 0)
        return;

    write_plane(fp, y, f->stride, left, top, w, h);
    write_plane(fp, uv, f->stride, left & ~1, top / 2, w, h / 2);
}

/* ---- access unit splitting -------------------------------------------- */

typedef struct {
    size_t start, len;      /* including the start code */
    int type;               /* NAL type */
    int vcl;
    int first_slice;
} nal_t;

static int nal_start_code_len(const uint8_t *p, size_t len)
{
    if (len >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1)
        return 4;
    if (len >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1)
        return 3;
    return 0;
}

/* Read one ue(v) from the NAL payload, skipping emulation prevention. */
typedef struct {
    const uint8_t *p;
    size_t len;
    size_t bit;
} bits_t;

static int bits_u(bits_t *b, int n)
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

static unsigned bits_ue(bits_t *b)
{
    int zeros = 0;
    unsigned v;
    while (zeros < 32 && bits_u(b, 1) == 0)
        zeros++;
    if (zeros == 0)
        return 0;
    v = (1u << zeros) - 1 + (unsigned)bits_u(b, zeros);
    return v;
}

static int h264_first_mb(const uint8_t *nal, size_t len)
{
    bits_t b;
    if (len < 2)
        return 0;
    b.p = nal + 1;
    b.len = len - 1;
    b.bit = 0;
    return (int)bits_ue(&b);
}

static int hevc_first_slice(const uint8_t *nal, size_t len)
{
    if (len < 3)
        return 0;
    return (nal[2] >> 7) & 1;
}

static int split_nals(const uint8_t *data, size_t len, int hevc, nal_t **out)
{
    size_t i = 0, cap = 64, n = 0;
    nal_t *v = malloc(cap * sizeof(*v));

    if (!v)
        return -1;

    while (i + 3 <= len) {
        int sc = nal_start_code_len(data + i, len - i);
        size_t next;
        if (!sc) {
            i++;
            continue;
        }
        next = i + sc;
        while (next + 3 <= len && !nal_start_code_len(data + next, len - next))
            next++;
        if (next + 3 > len)
            next = len;

        if (n == cap) {
            nal_t *g;
            cap *= 2;
            g = realloc(v, cap * sizeof(*v));
            if (!g) {
                free(v);
                return -1;
            }
            v = g;
        }
        v[n].start = i;
        v[n].len = next - i;
        v[n].type = hevc ? ((data[i + sc] >> 1) & 0x3f)
                         : (data[i + sc] & 0x1f);
        v[n].vcl = hevc ? (v[n].type < 32) : (v[n].type == 1 || v[n].type == 5);
        v[n].first_slice = 0;
        if (v[n].vcl) {
            const uint8_t *nal = data + i + sc;
            size_t nl = next - (i + sc);
            v[n].first_slice = hevc ? hevc_first_slice(nal, nl)
                                    : (h264_first_mb(nal, nl) == 0);
        }
        n++;
        i = next;
    }
    *out = v;
    return (int)n;
}

static int is_parameter_set(int hevc, int type)
{
    if (hevc)
        return type == 32 || type == 33 || type == 34;   /* VPS/SPS/PPS */
    return type == 7 || type == 8 || type == 6 || type == 9;
}

int main(int argc, char **argv)
{
    const char *codec = NULL, *in_path = NULL, *out_path = NULL;
    enum pvd_codec cc = PVD_H264;
    int mode_au = 0;
    int hevc = 0, vp9 = 0;
    uint8_t *stream;
    size_t stream_len;
    Pvd *d;
    FILE *out;
    char err[256];
    nal_t *nals = NULL;
    int n_nals = 0, i;
    long frames = 0;
    uint64_t ts = 0;
    int rc;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) codec = argv[++i];
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) in_path = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
        else if (!strcmp(argv[i], "--au")) mode_au = 1;
        else if (!strcmp(argv[i], "-v")) g_verbose = 1;
        else {
            fprintf(stderr, "usage: %s -c h264|h265|vp9 -i IN -o OUT "
                    "[--au] [-v]\n", argv[0]);
            return 2;
        }
    }
    if (!codec || !in_path || !out_path) {
        fprintf(stderr, "usage: %s -c h264|h265|vp9 -i IN -o OUT [--au] [-v]\n",
                argv[0]);
        return 2;
    }
    if (!strcmp(codec, "h264")) cc = PVD_H264;
    else if (!strcmp(codec, "h265")) { cc = PVD_HEVC; hevc = 1; }
    else if (!strcmp(codec, "vp9")) { cc = PVD_VP9; vp9 = 1; }
    else {
        fprintf(stderr, "pvd-probe: unsupported codec %s\n", codec);
        return 2;
    }

    stream = read_file(in_path, &stream_len);
    if (!stream)
        return 1;

    d = pvd_open(cc, 0, 0, err, sizeof(err));
    if (!d) {
        fprintf(stderr, "pvd-probe: pvd_open: %s\n", err);
        return 1;
    }

    out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "pvd-probe: cannot open %s: %s\n", out_path,
                strerror(errno));
        pvd_close(d);
        return 1;
    }

    if (vp9) {
        size_t pos = 32;
        while (pos + 12 <= stream_len) {
            uint32_t sz = (uint32_t)stream[pos] |
                          ((uint32_t)stream[pos + 1] << 8) |
                          ((uint32_t)stream[pos + 2] << 16) |
                          ((uint32_t)stream[pos + 3] << 24);
            size_t start = pos + 12;
            PvdFrame f;
            if (sz > stream_len - start)
                sz = (uint32_t)(stream_len - start);
            if (pvd_submit(d, stream + start, sz, ts++) != 0) {
                fprintf(stderr, "pvd-probe: submit failed at frame %llu\n",
                        (unsigned long long)ts);
                break;
            }
            while ((rc = pvd_dequeue(d, &f, 2000)) == 1) {
                write_frame(out, &f, 0, 0);
                if (g_verbose)
                    fprintf(stderr, "frame %ld ts=%llu %dx%d\n", frames,
                            (unsigned long long)f.ts, f.crop_w, f.crop_h);
                pvd_release(d, &f);
                frames++;
            }
            if (rc < 0)
                break;
            pos = start + sz;
        }
    } else {
        n_nals = split_nals(stream, stream_len, hevc, &nals);
        if (n_nals < 0) {
            fprintf(stderr, "pvd-probe: cannot split NALs\n");
            pvd_close(d);
            return 1;
        }

        for (i = 0; i < n_nals; i++) {
            size_t au_start, au_end;
            PvdFrame f;

            if (!mode_au) {
                au_start = nals[i].start;
                au_end = nals[i].start + nals[i].len;
            } else {
                int j;
                /* An access unit starts at a parameter set or at the first
                 * slice of a picture and runs to the next such NAL. */
                if (!(is_parameter_set(hevc, nals[i].type) ||
                      (nals[i].vcl && nals[i].first_slice)))
                    continue;
                au_start = nals[i].start;
                au_end = nals[i].start + nals[i].len;
                for (j = i + 1; j < n_nals; j++) {
                    if (is_parameter_set(hevc, nals[j].type) ||
                        (nals[j].vcl && nals[j].first_slice))
                        break;
                    au_end = nals[j].start + nals[j].len;
                }
                i = j - 1;
            }

            if (pvd_submit(d, stream + au_start, au_end - au_start, ts++) != 0) {
                fprintf(stderr, "pvd-probe: submit failed at unit %llu\n",
                        (unsigned long long)ts);
                break;
            }
            while ((rc = pvd_dequeue(d, &f, 3000)) == 1) {
                write_frame(out, &f, 0, 0);
                if (g_verbose)
                    fprintf(stderr, "frame %ld ts=%llu %dx%d stride=%d "
                            "slice=%d\n", frames, (unsigned long long)f.ts,
                            f.crop_w, f.crop_h, f.stride, f.slice);
                pvd_release(d, &f);
                frames++;
            }
            if (rc < 0) {
                fprintf(stderr, "pvd-probe: decoder error\n");
                break;
            }
        }
    }

    /* Drain whatever the decoder is still holding. */
    for (;;) {
        PvdFrame f;
        rc = pvd_dequeue(d, &f, 1000);
        if (rc != 1)
            break;
        write_frame(out, &f, 0, 0);
        pvd_release(d, &f);
        frames++;
    }

    fclose(out);
    free(nals);
    free(stream);
    fprintf(stderr, "pvd-probe: %ld frames, error=%d\n", frames, pvd_error(d));
    pvd_close(d);
    return frames > 0 ? 0 : 1;
}
