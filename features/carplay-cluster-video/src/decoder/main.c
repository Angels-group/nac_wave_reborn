/*
 * main.c — bench harness for the VPU decoder.
 *
 * Reads an H.264 Annex-B file into memory, runs it through the decoder, and
 * writes every decoded frame to an output file as NV12 (Y plane, then
 * interleaved CbCr), with the frame buffer stride stripped down to the
 * visible width. This exists only to exercise vpu_decoder on real hardware;
 * it is not part of any deployed component.
 *
 * Usage:  vpu_decode_test <input.h264> <output.nv12>
 *
 * Inspect the result with, e.g.:
 *   ffplay -f rawvideo -pix_fmt nv12 -video_size WxH output.nv12
 * (W and H are printed on stderr once the sequence header is read.)
 */

#include <stdio.h>
#include <stdlib.h>

#include "vpu_decoder.h"

typedef struct {
    FILE *out;
    long frames;
    int reported_size;
} SinkCtx;

static int write_frame(const VpuFrame *f, void *user)
{
    SinkCtx *ctx = (SinkCtx *)user;

    if (!ctx->reported_size) {
        fprintf(stderr, "first frame: %dx%d (stride %d)\n",
                f->width, f->height, f->stride);
        ctx->reported_size = 1;
    }

    /* Y plane: height rows of `width` bytes, skipping stride padding. */
    for (int row = 0; row < f->height; row++) {
        if (fwrite(f->y + (size_t)row * f->stride, 1, (size_t)f->width, ctx->out)
            != (size_t)f->width) {
            return 1;
        }
    }
    /* Interleaved CbCr: height/2 rows of `width` bytes. */
    for (int row = 0; row < f->height / 2; row++) {
        if (fwrite(f->uv + (size_t)row * f->stride, 1, (size_t)f->width, ctx->out)
            != (size_t)f->width) {
            return 1;
        }
    }

    ctx->frames++;
    return 0;
}

static unsigned char *read_whole_file(const char *path, size_t *out_size)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long len = ftell(fp);
    if (len < 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);

    unsigned char *buf = malloc((size_t)len);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1, (size_t)len, fp) != (size_t)len) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_size = (size_t)len;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <input.h264> <output.nv12>\n", argv[0]);
        return 2;
    }

    size_t size = 0;
    unsigned char *data = read_whole_file(argv[1], &size);
    if (!data) {
        fprintf(stderr, "cannot read input file: %s\n", argv[1]);
        return 1;
    }

    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        fprintf(stderr, "cannot open output file: %s\n", argv[2]);
        free(data);
        return 1;
    }

    VpuDecStatus status = VPU_DEC_OK;
    VpuDecoder *dec = vpu_decoder_create(&status);
    if (!dec) {
        fprintf(stderr, "decoder create failed: %s\n", vpu_decoder_strstatus(status));
        fclose(out);
        free(data);
        return 1;
    }

    SinkCtx ctx = { out, 0, 0 };
    status = vpu_decoder_run(dec, data, size, write_frame, &ctx);

    vpu_decoder_destroy(dec);
    fclose(out);
    free(data);

    if (status != VPU_DEC_OK) {
        fprintf(stderr, "decode ended with: %s\n", vpu_decoder_strstatus(status));
        return 1;
    }
    fprintf(stderr, "decoded %ld frame(s)\n", ctx.frames);
    return 0;
}
