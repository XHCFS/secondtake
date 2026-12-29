/* SPDX-License-Identifier: Apache-2.0 */
#include "nbc.h"
#include "nbl.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FIT_FRAMES 109
#define NPY_HEADER_SIZE 128

typedef struct {
    FILE *file;
    long data;
    int frames, height, width, is_signed, block;
} Npy;

static void die(const char *message)
{
    fprintf(stderr, "nbc: %s\n", message);
    exit(1);
}

static void *grow(void *old, size_t size)
{
    void *p = realloc(old, size);
    if (!p)
        die("out of memory");
    return p;
}

static void *alloc(size_t size)
{
    return grow(NULL, size);
}

static FILE *open_file(const char *path, const char *mode)
{
    FILE *f = fopen(path, mode);
    if (!f) {
        perror(path);
        exit(1);
    }
    return f;
}

static FILE *open_output(const char *path, FILE *input)
{
    struct stat in, out;
    if (!fstat(fileno(input), &in) && !stat(path, &out) && in.st_dev == out.st_dev && in.st_ino == out.st_ino)
        die("input and output are the same file");
    return open_file(path, "wb");
}

static void seek(FILE *f, long at)
{
    if (fseek(f, at, SEEK_SET))
        die("not a seekable file");
}

static void put(FILE *f, const void *p, size_t size)
{
    if (fwrite(p, 1, size, f) != size)
        die("write failed");
}

static void get(FILE *f, void *p, size_t size)
{
    if (fread(p, 1, size, f) != size)
        die("file is cut short");
}

static size_t put_packet(FILE *f, const uint8_t *packet, size_t size)
{
    uint8_t bytes[4];
    int n = 0;
    size_t left = size;
    if (size >> 28)
        die("packet is too large");
    for (; left > 127; left >>= 7)
        bytes[n++] = left | 128;
    bytes[n++] = left;
    if (f) {
        put(f, bytes, n);
        put(f, packet, size);
    }
    return n + size;
}

static int get_size(FILE *f)
{
    int size = 0;
    for (int shift = 0; shift < 28; shift += 7) {
        int c = getc(f);
        if (c == EOF)
            return shift ? 0 : -1;
        size |= (c & 127) << shift;
        if (c < 128)
            return size;
    }
    return 0;
}

static void close_output(FILE *f)
{
    if (fclose(f))
        die("write failed");
}

static void print_speed(const char *what, double pixels)
{
    double seconds = (double)clock() / CLOCKS_PER_SEC;
    struct rusage use;
    getrusage(RUSAGE_SELF, &use);
    printf("%s=%.1fs %.1fMpx/s peak=%ldMB\n", what, seconds, pixels / seconds / 1e6, use.ru_maxrss / 1024);
}

static Npy npy_open(const char *path)
{
    Npy a = {.file = open_file(path, "rb")};
    unsigned char h[12];
    char dict[1024] = "";
    get(a.file, h, sizeof h);
    if (memcmp(h, "\x93NUMPY", 6))
        die("not a .npy file");
    long at = h[6] == 1 ? 10 : 12;
    long size = h[8] | h[9] << 8 | (h[6] == 1 ? 0 : h[10] << 16 | (long)h[11] << 24);
    a.data = at + size;
    seek(a.file, at);
    get(a.file, dict, size < (long)sizeof dict ? size : (long)sizeof dict - 1);
    a.is_signed = !!strstr(dict, "'descr': '<i2'");
    if (!a.is_signed && !strstr(dict, "'descr': '<u2'"))
        die("dtype must be <u2 or <i2");
    const char *shape = strstr(dict, "'shape': (");
    int shape_end = 0;
    if (shape)
        sscanf(shape, "'shape': (%9d, %9d, %9d)%n", &a.frames, &a.height, &a.width, &shape_end);
    if (!shape_end || !strstr(dict, "'fortran_order': False"))
        die("shape must be (frames, y, x) in C order");
    if (a.frames < 1)
        die("no frame");
    if (fseek(a.file, 0, SEEK_END) || ftell(a.file) < a.data + 2. * a.height * a.width * a.frames)
        die("file is cut short");
    return a;
}

static void npy_put_header(FILE *f, int frames, int height, int width, int is_signed)
{
    char h[NPY_HEADER_SIZE + 1];
    memcpy(h, "\x93NUMPY\x01\x00\x76\x00", 10);
    int n = 10 + sprintf(h + 10, "{'descr': '<%c2', 'fortran_order': False, 'shape': (%d, %d, %d), }",
                         is_signed ? 'i' : 'u', frames, height, width);
    memset(h + n, ' ', NPY_HEADER_SIZE - n);
    h[NPY_HEADER_SIZE - 1] = '\n';
    put(f, h, NPY_HEADER_SIZE);
}

static int read_rows(void *source, int frame, int y, int rows, uint16_t *to)
{
    const Npy *a = source;
    ssize_t size = 2 * (ssize_t)rows * a->width;
    if (pread(fileno(a->file), to, size, a->data + 2 * (((long)a->block + frame) * a->height + y) * a->width) != size)
        die("file is cut short");
    return 0;
}

static bool encode_if_small_enough(const char *source, const char *target, double ratio)
{
    Npy a = npy_open(source);
    NblEncoder *e = nbl_encoder_new(a.height, a.width, a.is_signed);
    if (!e)
        die("out of memory or frame size out of range");
    FILE *out = NULL;
    uint8_t header[NBL_HEADER_SIZE];
    nbl_write_header(header, a.height, a.width, a.is_signed);
    int packets = 1;
    for (int n; packets && a.block < a.frames; a.block += n) {
        n = nbl_block_frames(a.height, a.width, a.frames - a.block);
        packets = nbl_encode_from(e, read_rows, &a, n, ratio);
        if (packets < 0) {
            if (out)
                remove(target);
            die("out of memory");
        }
        if (packets && !out) {
            out = open_output(target, a.file);
            put(out, header, sizeof header);
        }
        for (int i = 0; i < packets; i++) {
            size_t size;
            const uint8_t *packet = nbl_packet(e, i, &size);
            put_packet(out, packet, size);
        }
    }
    double pixels = (double)a.height * a.width * a.frames, size = out ? ftell(out) : 0;
    if (out)
        close_output(out);
    if (packets) {
        printf("%s ratio=%.3f bits=%.3f size=%.0f lossy ", source, 2 * pixels / size, 8 * size / pixels, size);
        print_speed("enc", pixels);
    }
    nbl_encoder_free(e);
    fclose(a.file);
    return packets;
}

static bool encode(const char *source, const char *target, double ratio)
{
    Npy a = npy_open(source);
    NbcEncoder *e = nbc_encoder_new(a.height, a.width, a.is_signed);
    if (!e)
        die("out of memory or frame size out of range");
    size_t frame_size = 2 * (size_t)a.height * a.width;
    uint16_t *frame = alloc(frame_size);
    uint8_t *packet = alloc(nbc_packet_bound(a.height, a.width));
    seek(a.file, a.data);
    for (int t = 0; target && t < a.frames && t < FIT_FRAMES; t++) {
        get(a.file, frame, frame_size);
        nbc_encode(e, frame, 0, packet);
    }

    FILE *out = target ? open_output(target, a.file) : NULL;
    uint8_t header[NBC_HEADER_SIZE];
    nbc_write_header(header, a.height, a.width, a.is_signed);
    if (out)
        put(out, header, sizeof header);
    int weighted = 0;
    double pixels = (double)frame_size / 2 * a.frames, size = sizeof header;
    seek(a.file, a.data);
    for (int t = 0; t < a.frames && size * ratio <= 2 * pixels; t++) {
        get(a.file, frame, frame_size);
        size += put_packet(out, packet, nbc_encode(e, frame, !t, packet));
        weighted |= packet[0] & NBC_WEIGHTS;
    }
    if (out) {
        close_output(out);
        printf("%s ratio=%.3f bits=%.3f size=%.0f nb=%d ", source, 2 * pixels / size, 8 * size / pixels, size, !!weighted);
        print_speed("enc", pixels);
    }
    nbc_encoder_free(e);
    free(frame);
    free(packet);
    fclose(a.file);
    return size * ratio <= 2 * pixels;
}

static void decode(const char *source, const char *target)
{
    FILE *in = open_file(source, "rb");
    uint8_t header[NBC_HEADER_SIZE];
    int height, width, is_signed, frames = 0;
    get(in, header, sizeof header);
    bool lossy = !nbl_read_header(header, &height, &width, &is_signed);
    if (!lossy && nbc_read_header(header, &height, &width, &is_signed))
        die("not an NBC3 or NBL1 file");
    NbcDecoder *exact = lossy ? NULL : nbc_decoder_from_header(header);
    NblDecoder *coarse = lossy ? nbl_decoder_from_header(header) : NULL;
    if (!exact && !coarse)
        die("out of memory");
    size_t frame_size = 2 * (size_t)height * width, room = 0;
    uint16_t *decoded = alloc((lossy ? NBL_GROUP : 1) * frame_size);
    uint8_t *packet = NULL;
    FILE *out = open_output(target, in);
    npy_put_header(out, 0, height, width, is_signed);
    bool damaged = false, bad_crc = false;
    for (int size; !damaged && (size = get_size(in)) >= 0;) {
        if ((size_t)size > room) {
            void *more = lossy || (size_t)size <= nbc_packet_bound(height, width) ? realloc(packet, size) : NULL;
            if (!more) {
                damaged = true;
                break;
            }
            packet = more, room = size;
        }
        damaged = fread(packet, 1, size, in) != (size_t)size || (lossy && size && (packet[0] & NBL_BLOCK) && nbl_frames_left(coarse));
        int n = damaged ? -1 : lossy ? nbl_decode(coarse, packet, size, decoded)
                                     : nbc_decode(exact, packet, size, decoded);
        if (n < 0)
            bad_crc = lossy ? nbl_decoder_last_error(coarse) == NBL_BAD_CRC
                            : nbc_decoder_last_error(exact) == NBC_BAD_CRC;
        if (!lossy && !n)
            n = 1;
        damaged = n < 0;
        if (n > 0) {
            put(out, decoded, n * frame_size);
            frames += n;
        }
    }
    damaged = damaged || (lossy && nbl_frames_left(coarse));
    seek(out, 0);
    npy_put_header(out, frames, height, width, is_signed);
    close_output(out);
    if (damaged || ferror(in)) {
        fprintf(stderr, "nbc: %s %s, only the first %d frames were decoded\n", source,
                bad_crc ? "has a checksum mismatch" : "is damaged or cut short", frames);
        exit(1);
    }
    printf("%s ", source);
    print_speed("dec", (double)frame_size / 2 * frames);
    nbc_decoder_free(exact);
    nbl_decoder_free(coarse);
    free(decoded);
    free(packet);
    fclose(in);
}

int main(int argc, char **argv)
{
    char *end = "";
    double ratio = argc == 4 ? strtod(argv[3], &end) : 0;
    if (argc == 4 && !strcmp(argv[1], "-d"))
        decode(argv[2], argv[3]);
    else if (argc == 3)
        encode(argv[1], argv[2], 0);
    else if (argc == 4 && ratio >= 1 && !*end) {
        bool exact = encode(argv[1], NULL, ratio);
        if (!exact && !encode_if_small_enough(argv[1], argv[2], ratio)) {
            printf("%s cannot be made %g times smaller, stored without loss instead\n", argv[1], ratio);
            exact = true;
        }
        if (exact)
            encode(argv[1], argv[2], 0);
    } else
        die("usage: nbc IN.npy OUT.nbc | nbc IN.npy OUT.nbl RATIO | nbc -d IN OUT.npy");
    return 0;
}
