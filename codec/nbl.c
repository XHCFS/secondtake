/* SPDX-License-Identifier: Apache-2.0 */
#include "nbl.h"
#include "nbc.h"
#include "rans.h"
#include "crc.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __FAST_MATH__
#error "nbl.c needs exact floating point, build it without -ffast-math"
#endif

#if defined(__x86_64__) && defined(__GLIBC__) && defined(__has_attribute)
#if __has_attribute(target_clones)
#define ALSO_FOR_AVX2 __attribute__((target_clones("avx2", "default")))
#endif
#endif
#ifndef ALSO_FOR_AVX2
#define ALSO_FOR_AVX2
#endif

#define G NBL_GROUP
#define ORDER 3
#define PATCH 32
#define PATCH_PIXELS (PATCH * PATCH)
#define TILE_ROWS 4
#define TILE (TILE_ROWS * PATCH)
#define BANDS 5
#define POINTS 43
#define OFFSETS 32
#define OFFSETS_PER_NUMBER 12
#define KNOWN 255
#define LOOK_BITS 8
#define POINT_MAX (1 << 28)
#define STATES 4
#define STATES_FROM 16384
#define FRAMES_MAX (1 << 20)
#define BLOCK_BYTES (256 << 20)
#define BLOCK_FRAMES_MIN 256
#define FIT_FRAMES 109
#define STILL_LEVEL (-17)

enum { LINEAR = 2, NO_PROJECTION = 4 };

static const float HALF_ROOT = 0.70710678f;
static const uint8_t BAND_OF[2][G] = {{0, 3, 2, 3, 1, 3, 2, 3}, {4, 4, 4, 4, 4, 4, 4, 4}};

static const double SHARE[POINTS / 2] = {1e-5, 1e-4, 3e-4, 1e-3, 3e-3, .01, .02, .035, .06, .09, .13,
                                         .17,  .21,  .25,  .29,  .33,  .37, .41, .45,  .48, .5};

typedef struct {
    double x[POINTS], z[POINTS], p[POINTS], area[POINTS], low, high;
} Curve;

typedef struct {
    uint32_t start, size;
    float value;
} Symbol;

typedef struct {
    int first, known;
    uint8_t look[OFFSETS][1 << LOOK_BITS];
    Symbol symbol[OFFSETS][KNOWN + 1];
} Table;

typedef struct {
    int16_t (*x)[ORDER], y[ORDER];
    float *gain;
} Filter;

typedef struct {
    int height, width, pixels, columns, patches, sign_flip;
    size_t stride;
    uint32_t seed;
    int flags, frames, still_count;
    int16_t *level;
    uint16_t *mean_code, *still_value;
    uint8_t *still;
    float mean_step;
    int32_t mean_first;
    float *sd, *mean;
    Filter filter[2];
    float step[BANDS - 1];
    uint16_t share[BANDS];
    int32_t point[BANDS][POINTS];
    Curve curve[BANDS];
    Table *table;
    int *count, *first, *live, components;
    float unit;
    int16_t *time, *space;
    float *shrink, *u, *q, *left;
    float *plane, *above[2];
} Block;

typedef struct {
    uint8_t *data;
    size_t size, room, most;
    int failed, full;
} Buffer;

struct NblDecoder {
    Block b;
    int groups;
    uint8_t *offset;
    const uint8_t *in, *end;
    uint64_t state[STATES];
    uint8_t header[NBL_HEADER_SIZE];
    int last_error;
};

typedef struct {
    const uint8_t *at, *end;
    NblDecoder *decoder;
    int failed;
} Reader;

static uint8_t *extend(Buffer *b, size_t size)
{
    if (b->most && b->size + size > b->most) {
        b->full = 1;
        return NULL;
    }
    if (b->size + size > b->room) {
        size_t room = 2 * b->room + size;
        uint8_t *data = realloc(b->data, room);
        if (!data) {
            b->failed = 1;
            return NULL;
        }
        b->data = data, b->room = room;
    }
    b->size += size;
    return b->data + b->size - size;
}

static void put_bytes(Buffer *b, const void *p, size_t size)
{
    uint8_t *to = extend(b, size);
    if (to && size)
        memcpy(to, p, size);
}

static void put16(Buffer *b, int v)
{
    put_bytes(b, (uint8_t[]){v & 255, v >> 8 & 255}, 2);
}

static void put32(Buffer *b, uint32_t v)
{
    uint8_t p[4];
    write32(p, v);
    put_bytes(b, p, 4);
}

static void put_float(Buffer *b, float v)
{
    uint32_t bits;
    memcpy(&bits, &v, 4);
    put32(b, bits);
}

static void put_number(Buffer *b, uint32_t v)
{
    for (; v > 127; v >>= 7)
        put_bytes(b, &(uint8_t){v | 128}, 1);
    put_bytes(b, &(uint8_t){v}, 1);
}

static int number_size(size_t v)
{
    int n = 1;
    for (; v > 127; v >>= 7)
        n++;
    return n;
}

static const uint8_t *take(Reader *r, size_t size)
{
    static const uint8_t nothing[4];
    if ((size_t)(r->end - r->at) < size) {
        r->failed = 1;
        return size <= sizeof nothing ? nothing : NULL;
    }
    r->at += size;
    return r->at - size;
}

static int get16(Reader *r)
{
    const uint8_t *p = take(r, 2);
    return p[0] | p[1] << 8;
}

static uint32_t get32(Reader *r)
{
    return read32(take(r, 4));
}

static float get_float(Reader *r)
{
    uint32_t bits = get32(r);
    float v;
    memcpy(&v, &bits, 4);
    return v;
}

static uint32_t get_number(Reader *r)
{
    uint32_t v = 0;
    for (int shift = 0; shift < 35; shift += 7) {
        int c = *take(r, 1);
        v |= (uint32_t)(c & 127) << shift;
        if (c < 128)
            return v;
    }
    r->failed = 1;
    return 0;
}

static void put_movie(Buffer *b, const void *data, int frames, int height, int width)
{
    const uint16_t *x = data;
    size_t n = (size_t)height * width;
    NbcEncoder *e = nbc_encoder_new(height, width, 1);
    uint8_t *packet = e ? malloc(nbc_packet_bound(height, width)) : NULL;
    if (!packet)
        b->failed = 1;
    for (int t = 0; packet && frames > 1 && t < frames && t < FIT_FRAMES; t++)
        nbc_encode(e, x + t * n, 0, packet);
    for (int t = 0; packet && !b->full && t < frames; t++) {
        size_t size = nbc_encode(e, x + t * n, !t, packet);
        put_number(b, size);
        put_bytes(b, packet, size);
    }
    nbc_encoder_free(e);
    free(packet);
}

static void get_movie(Reader *r, void *data, int frames, int height, int width)
{
    uint16_t *x = data;
    if (r->failed)
        return;
    uint8_t header[NBC_HEADER_SIZE];
    nbc_write_header(header, height, width, 1);
    header[4] = 1 | (r->decoder->header[4] & STREAM_CRC);
    NbcDecoder *d = nbc_decoder_from_header(header);
    r->failed = !d;
    for (int t = 0; t < frames && !r->failed; t++) {
        uint32_t size = get_number(r);
        const uint8_t *packet = take(r, size);
        if (!r->failed && nbc_decode(d, packet, size, x + t * (size_t)height * width)) {
            if (nbc_decoder_last_error(d) == NBC_BAD_CRC)
                r->decoder->last_error = NBL_BAD_CRC;
            r->failed = 1;
        }
    }
    nbc_decoder_free(d);
}

static void put_smaller(Buffer *b, const int16_t *x, int frames, int height, int width)
{
    if (b->full)
        return;
    Buffer way[2] = {{.most = b->most ? b->most - b->size : 0}};
    if ((int64_t)frames * height <= INT32_MAX / width)
        put_movie(&way[1], x, 1, frames * height, width);
    else
        way[1].failed = 1;
    if (!way[1].failed && (!way[0].most || way[1].size < way[0].most))
        way[0].most = way[1].size;
    put_movie(&way[0], x, frames, height, width);
    int tall = way[0].failed || (!way[1].failed && (way[0].full || way[1].size < way[0].size));
    put_bytes(b, &(uint8_t){tall}, 1);
    put_bytes(b, way[tall].data, way[tall].size);
    b->failed |= way[tall].failed;
    b->full |= way[tall].full;
    free(way[0].data);
    free(way[1].data);
}

static void get_smaller(Reader *r, int16_t *x, int frames, int height, int width)
{
    int tall = *take(r, 1);
    if (tall > 1 || (tall && (int64_t)frames * height > INT32_MAX / width))
        r->failed = 1;
    else if (tall)
        get_movie(r, x, 1, frames * height, width);
    else
        get_movie(r, x, frames, height, width);
}

static double density(double z)
{
    if (fabs(z) > 9)
        return 0;
    double x = -z * z / 2048, s = 1;
    for (int i = 10; i; i--)
        s = 1 + s * x / i;
    for (int i = 0; i < 10; i++)
        s *= s;
    return s * 0.3989422804014327;
}

static double normal(double z)
{
    if (fabs(z) > 9)
        return z > 0;
    double term = z, s = z;
    for (int i = 3; fabs(term) > 1e-17 * fabs(s); i += 2)
        s += term *= z * z / i;
    double p = .5 + density(z) * s;
    return p > 0 ? p < 1 ? p : 1 : 0;
}

static double normal_area(double z)
{
    return z < -9 ? 0 : z > 9 ? z : z * normal(z) + density(z);
}

static double normal_inverse(double p, double low, double high)
{
    for (int i = 0; i < 48; i++) {
        double z = (low + high) / 2;
        if (normal(z) < p)
            low = z;
        else
            high = z;
    }
    return (low + high) / 2;
}

static void curve_set(Curve *c, const int32_t point[POINTS], double count)
{
    double end = .5 / count < SHARE[0] / 2 ? .5 / count : SHARE[0] / 2;
    for (int i = 0; i < POINTS; i++)
        c->x[i] = point[i] / 256.;
    for (int i = 0; i <= POINTS / 2; i++) {
        c->z[i] = i == POINTS / 2 ? 0 : normal_inverse(i ? SHARE[i - 1] : end, -9, 0);
        c->z[POINTS - 1 - i] = -c->z[i];
    }
    for (int i = 0; i < POINTS; i++)
        c->p[i] = normal(c->z[i]);
    c->low = (c->z[1] - c->z[0]) / (c->x[1] - c->x[0] + .01);
    c->high = (c->z[POINTS - 1] - c->z[POINTS - 2]) / (c->x[POINTS - 1] - c->x[POINTS - 2] + .01);
    c->area[0] = normal_area(c->z[0]) / c->low;
    for (int i = 1; i < POINTS; i++) {
        double width = c->x[i] - c->x[i - 1], rise = c->z[i] - c->z[i - 1];
        c->area[i] = c->area[i - 1] + (width > 0 ? (normal_area(c->z[i]) - normal_area(c->z[i - 1])) * width / rise : 0);
    }
}

static double curve_place(const Curve *c, double u, int *i, double *slope)
{
    int k = POINTS - 1;
    while (k > 0 && c->x[k] > u)
        k--;
    *i = k;
    *slope = u < c->x[0] ? c->low : k == POINTS - 1 ? c->high : (c->z[k + 1] - c->z[k]) / (c->x[k + 1] - c->x[k]);
    return c->z[k] + (u - c->x[k]) * *slope;
}

static double curve_share(const Curve *c, double u)
{
    int i;
    double slope;
    return normal(curve_place(c, u, &i, &slope));
}

static double curve_area(const Curve *c, double u)
{
    int i;
    double slope, z = curve_place(c, u, &i, &slope);
    return c->area[i] + (normal_area(z) - normal_area(c->z[i])) / slope;
}

static double value_that_keeps_curve(const Curve *c, double y, double step)
{
    double p = (curve_area(c, y + step / 2) - curve_area(c, y - step / 2)) / step;
    if (!(p > c->p[0]))
        return c->x[0];
    if (p >= c->p[POINTS - 1])
        return c->x[POINTS - 1];
    int i = 0;
    while (c->p[i + 1] <= p)
        i++;
    if (c->x[i + 1] == c->x[i])
        return c->x[i];
    double z = normal_inverse(p, c->z[i], c->z[i + 1]);
    return c->x[i] + (z - c->z[i]) * (c->x[i + 1] - c->x[i]) / (c->z[i + 1] - c->z[i]);
}

static double offset(int j)
{
    return (j + .5) / OFFSETS - .5;
}

static double decoded_value(const Curve *c, double k, int j, double step, int flags)
{
    double y = (k - offset(j)) * step;
    return flags & LINEAR ? y / sqrt(1 + step * step / 12) : value_that_keeps_curve(c, y, step);
}

static void table_frequencies(Table *t, const Curve *c, double step)
{
    double low = floor(c->x[0] / step - .5), high = ceil(c->x[POINTS - 1] / step + .5);
    double middle = floor(c->x[POINTS / 2] / step + .5);
    if (low < middle - KNOWN / 2)
        low = middle - KNOWN / 2;
    if (high > middle + KNOWN / 2)
        high = middle + KNOWN / 2;
    int n = t->known = (int)(high - low) + 1;
    t->first = (int)low;
    for (int j = 0; j < OFFSETS; j++) {
        double p[KNOWN + 1], sum = 0;
        double first = curve_share(c, (low - offset(j) - .5) * step), last = first;
        for (int s = 0; s <= n; s++) {
            double next = s < n ? curve_share(c, (low + s - offset(j) + .5) * step) : last;
            p[s] = s < n ? next - last : first + 1 - last;
            if (p[s] < 1. / (1 << FREQ_BITS))
                p[s] = 1. / (1 << FREQ_BITS);
            sum += p[s];
            last = next;
        }
        Symbol *symbol = t->symbol[j];
        uint32_t rest = 1 << FREQ_BITS;
        int best = 0;
        for (int s = 0; s <= n; s++) {
            if (p[s] > p[best])
                best = s;
            symbol[s].size = 1 + (uint32_t)(p[s] / sum * ((1 << FREQ_BITS) - n - 1));
            rest -= symbol[s].size;
        }
        symbol[best].size += rest;
        symbol[0].start = 0;
        for (int s = 1; s <= n; s++)
            symbol[s].start = symbol[s - 1].start + symbol[s - 1].size;
    }
}

static void table_values(Table *t, const Curve *c, double step, int flags)
{
    for (int j = 0; j < OFFSETS; j++) {
        Symbol *symbol = t->symbol[j];
        for (int s = 0; s < t->known; s++)
            symbol[s].value = (float)decoded_value(c, t->first + s, j, step, flags);
        for (int k = 0, s = 0; k < 1 << LOOK_BITS; k++) {
            while (symbol[s].start + symbol[s].size <= (uint32_t)k << (FREQ_BITS - LOOK_BITS))
                s++;
            t->look[j][k] = s;
        }
    }
}

static double band_step(const Block *b, int band)
{
    return b->step[band < BANDS - 1 ? band : 2];
}

static int band_frames(const Block *b, int band)
{
    int groups = b->frames / G;
    return band == 4 ? b->frames % G : band == 3 ? 4 * groups : band == 2 ? 2 * groups : groups;
}

static void offsets(uint64_t seed, uint64_t from, size_t count, uint8_t *out)
{
    uint64_t n = from / OFFSETS_PER_NUMBER;
    int skip = from % OFFSETS_PER_NUMBER;
    for (size_t i = 0; i < count; n++, skip = 0) {
        uint64_t z = seed + (n + 1) * 0x9E3779B97F4A7C15u;
        z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9u;
        z = (z ^ z >> 27) * 0x94D049BB133111EBu;
        z ^= z >> 31;
        if (!skip && count - i >= OFFSETS_PER_NUMBER) {
            for (int k = 0; k < OFFSETS_PER_NUMBER; k++)
                out[i + k] = z >> 5 * k & (OFFSETS - 1);
            i += OFFSETS_PER_NUMBER;
            continue;
        }
        for (int k = skip; k < OFFSETS_PER_NUMBER && i < count; k++)
            out[i++] = z >> 5 * k & (OFFSETS - 1);
    }
}

static uint64_t group_seed(const Block *b, int group)
{
    return (uint64_t)b->seed << 32 | (uint32_t)group;
}

static int strip_rows(const Block *b, int y0)
{
    return b->height - y0 < PATCH ? b->height - y0 : PATCH;
}

static float *plane_row(const Block *b, int y)
{
    return b->plane + (y + ORDER) * b->stride + ORDER * G;
}

static void get_rows_above(const Block *b, int y0, const float *above)
{
    size_t size = ORDER * b->stride * sizeof *above;
    if (y0)
        memcpy(b->plane, above, size);
    else
        memset(b->plane, 0, size);
}

static void keep_last_rows(const Block *b, int rows, float *above)
{
    memcpy(above, b->plane + rows * b->stride, ORDER * b->stride * sizeof *above);
}

static int group_frames(const Block *b, int group, int at[G])
{
    for (int c = 0; c < G; c++)
        at[c] = group * G + c;
    return b->frames - group * G < G ? b->frames - group * G : G;
}

static void clear_still(const Block *b, int y, float *row)
{
    if (!b->still_count)
        return;
    const uint8_t *still = b->still + (size_t)y * b->width;
    for (int x = 0; x < b->width; x++)
        if (still[x])
            memset(row + x * G, 0, G * sizeof *row);
}

static void taps(const int16_t code[ORDER], float f[ORDER])
{
    for (int j = 0; j < ORDER; j++)
        f[j] = code[j] / 4096.f;
}

ALSO_FOR_AVX2 static void filter_x(const Block *b, const Filter *filter, int y0, int rows)
{
    for (int y = 0; y < rows; y++) {
        for (int k = b->columns - 1; k >= 0; k--) {
            float *restrict p = plane_row(b, y) + k * PATCH * G;
            float before[(ORDER + PATCH) * G], f[ORDER];
            int count = (b->width - k * PATCH < PATCH ? b->width - k * PATCH : PATCH) * G;
            memcpy(before, p - ORDER * G, sizeof before);
            taps(filter->x[k], f);
            for (int i = 0; i < count; i++)
                p[i] = p[i] + f[0] * before[i + 2 * G] + f[1] * before[i + G] + f[2] * before[i];
        }
        clear_still(b, y0 + y, plane_row(b, y));
    }
}

ALSO_FOR_AVX2 static void filter_y(const Block *b, const Filter *filter, int y0, int rows)
{
    float f[ORDER];
    taps(filter->y, f);
    for (int y = rows - 1; y >= 0; y--) {
        float *restrict p = plane_row(b, y);
        const float *restrict p1 = p - b->stride, *restrict p2 = p1 - b->stride, *restrict p3 = p2 - b->stride;
        for (int k = 0; k < b->columns; k++) {
            int from = k * PATCH * G, to = (k + 1 < b->columns ? (k + 1) * PATCH : b->width) * G;
            float scale = 1 / filter->gain[k];
            for (int i = from; i < to; i++)
                p[i] = (p[i] + f[0] * p1[i] + f[1] * p2[i] + f[2] * p3[i]) * scale;
        }
        clear_still(b, y0 + y, p);
    }
}

static void apply_filter(const Block *b, int which, int y0, int rows)
{
    filter_x(b, &b->filter[which], y0, rows);
    get_rows_above(b, y0, b->above[which]);
    keep_last_rows(b, rows, b->above[which]);
    filter_y(b, &b->filter[which], y0, rows);
}

static void unfilter(const Block *b, const Filter *filter, int y0, int rows, float *above)
{
    float fy[ORDER], f[ORDER] = {0};
    taps(filter->y, fy);
    get_rows_above(b, y0, above);
    for (int y = 0; y < rows; y++) {
        float *restrict p = plane_row(b, y);
        const float *restrict p1 = p - b->stride, *restrict p2 = p1 - b->stride, *restrict p3 = p2 - b->stride;
        for (int k = 0; k < b->columns; k++) {
            int from = k * PATCH * G, to = (k + 1 < b->columns ? (k + 1) * PATCH : b->width) * G;
            float gain = filter->gain[k];
            for (int i = from; i < to; i++)
                p[i] = p[i] * gain - fy[2] * p3[i] - fy[1] * p2[i] - fy[0] * p1[i];
        }
        clear_still(b, y0 + y, p);
    }
    keep_last_rows(b, rows, above);
    for (int y = 0; y < rows; y++) {
        float *row = plane_row(b, y);
        const uint8_t *still = b->still + (size_t)(y0 + y) * b->width;
        for (int x = 0; x < b->width; x++) {
            float *restrict p = row + x * G;
            const float *restrict before = p - 3 * G;
            if (x % PATCH == 0)
                taps(filter->x[x / PATCH], f);
            if (still[x])
                continue;
            for (int c = 0; c < G; c++)
                p[c] = p[c] - f[2] * before[c] - f[1] * before[c + G] - f[0] * before[c + 2 * G];
        }
    }
}

static void haar(const Block *b, int rows, int back)
{
    static const uint8_t pair[7][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {4, 6}, {0, 4}};
    for (int y = 0; y < rows; y++) {
        float *row = plane_row(b, y);
        for (int x = 0; x < b->width; x++) {
            float *p = row + x * G;
            for (int k = 0; k < 7; k++) {
                const uint8_t *i = pair[back ? 6 - k : k];
                float s = (p[i[0]] + p[i[1]]) * HALF_ROOT, d = (p[i[0]] - p[i[1]]) * HALF_ROOT;
                p[i[0]] = s, p[i[1]] = d;
            }
        }
    }
}

ALSO_FOR_AVX2 static void spread(const float *restrict u, const float (*restrict weight)[G], int r, float (*restrict sum)[TILE])
{
    memset(sum, 0, G * sizeof *sum);
    for (int c = 0; c < G; c++) {
        float *restrict to = sum[c];
        int k = 0;
        for (; k + 4 <= r; k += 4) {
            const float *restrict a = u + k * TILE;
            float w0 = weight[k][c], w1 = weight[k + 1][c], w2 = weight[k + 2][c], w3 = weight[k + 3][c];
            for (int i = 0; i < TILE; i++)
                to[i] = to[i] + a[i] * w0 + a[TILE + i] * w1 + a[2 * TILE + i] * w2 + a[3 * TILE + i] * w3;
        }
        for (; k < r; k++)
            for (int i = 0; i < TILE; i++)
                to[i] += u[k * TILE + i] * weight[k][c];
    }
}

static void gather(const float *restrict q, const float *restrict p, int r, float (*restrict sum)[G])
{
    for (int x = 0; x < PATCH; x += 4, p += 4 * G)
        for (int k = 0; k < r; k++) {
            const float *restrict a = q + k * TILE + x;
            for (int c = 0; c < G; c++)
                sum[k][c] = sum[k][c] + a[0] * p[c] + a[1] * p[G + c] + a[2] * p[2 * G + c] + a[3] * p[3 * G + c];
        }
}

static float course(const Block *b, int t, int component)
{
    return b->time[(size_t)t * b->components + component] * b->shrink[component];
}

static void add_model(const Block *b, const int *at, const int *less, int n, float scale, int y0, int rows)
{
    for (int column = 0; column < b->columns; column++) {
        int patch = y0 / PATCH * b->columns + column, r = b->count[patch], first = b->first[patch], x0 = column * PATCH;
        int width = b->width - x0 < PATCH ? b->width - x0 : PATCH;
        if (!r)
            continue;
        float weight[PATCH_PIXELS][G], sum[G][TILE];
        for (int k = 0; k < r; k++)
            for (int c = 0; c < G; c++)
                weight[k][c] = c < n ? scale * (course(b, at[c], first + k) - (less ? course(b, less[c], first + k) : 0)) : 0;
        for (int y = 0; y < rows; y++) {
            float *restrict p = plane_row(b, y) + x0 * G;
            if (y % TILE_ROWS == 0)
                spread(b->u + (size_t)first * PATCH_PIXELS + (size_t)y * PATCH * r, weight, r, sum);
            for (int i = y % TILE_ROWS * PATCH, end = i + width; i < end; i++, p += G)
                for (int c = 0; c < G; c++)
                    p[c] += sum[c][i];
        }
    }
}

static void project(const Block *b, int tail, int y0, int rows)
{
    for (int column = 0; column < b->columns; column++) {
        int patch = y0 / PATCH * b->columns + column, r = b->count[patch], x0 = column * PATCH;
        int width = b->width - x0 < PATCH ? b->width - x0 : PATCH;
        if (!r)
            continue;
        const float *q = b->q + (size_t)b->first[patch] * PATCH_PIXELS;
        float weight[PATCH_PIXELS][G], sum[G][TILE], scale[G];
        memset(weight, 0, r * sizeof *weight);
        for (int c = 0; c < G; c++)
            scale[c] = b->left[patch * BANDS + BAND_OF[tail][c]];
        for (int y = 0; y < rows; y++)
            gather(q + (size_t)(y / TILE_ROWS * r) * TILE + y % TILE_ROWS * PATCH, plane_row(b, y) + x0 * G, r, weight);
        for (int y = 0; y < rows; y++) {
            float *restrict p = plane_row(b, y) + x0 * G;
            if (y % TILE_ROWS == 0)
                spread(q + (size_t)y * PATCH * r, weight, r, sum);
            for (int i = y % TILE_ROWS * PATCH, end = i + width; i < end; i++, p += G)
                for (int c = 0; c < G; c++)
                    p[c] = (p[c] - sum[c][i]) * scale[c];
        }
    }
}

static float sample(const Block *b, uint16_t v)
{
    return (float)((v ^ b->sign_flip) - b->sign_flip);
}

static float level_sd(int level)
{
    double eighth = sqrt(sqrt(sqrt(2.))), v = 1;
    for (int i = 0; i < (level & 7); i++)
        v *= eighth;
    for (int i = (level - (level & 7)) / 8; i; i += i < 0 ? 1 : -1)
        v = i < 0 ? v / 2 : v * 2;
    return (float)v;
}

static int block_images(Block *b)
{
    b->still_count = 0;
    memset(b->live, 0, b->patches * sizeof *b->live);
    for (int i = 0; i < b->pixels; i++) {
        if (b->level[i] < STILL_LEVEL || b->level[i] > 8 * 17)
            return -1;
        b->still[i] = b->level[i] == STILL_LEVEL;
        b->still_count += b->still[i];
        b->live[i / b->width / PATCH * b->columns + i % b->width / PATCH] += !b->still[i];
        b->sd[i] = b->still[i] ? 0 : level_sd(b->level[i]);
        b->mean[i] = (float)(((double)b->mean_first + b->mean_code[i]) * b->mean_step);
    }
    return 0;
}

static int block_first(Block *b)
{
    b->components = 0;
    for (int p = 0; p < b->patches; p++) {
        b->first[p] = b->components;
        b->components += b->count[p];
    }
    free(b->time), free(b->space), free(b->shrink), free(b->u), free(b->q);
    b->time = b->space = NULL, b->shrink = b->u = b->q = NULL;
    size_t n = b->components, longest = b->frames > PATCH_PIXELS ? b->frames : PATCH_PIXELS;
    if (n >= SIZE_MAX / sizeof *b->u / longest)
        return -1;
    b->time = malloc((n * b->frames + 1) * sizeof *b->time);
    b->space = malloc((n * PATCH_PIXELS + 1) * sizeof *b->space);
    b->shrink = malloc((n + 1) * sizeof *b->shrink);
    b->u = malloc((n * PATCH_PIXELS + 1) * sizeof *b->u);
    return b->time && b->space && b->shrink && b->u ? 0 : -1;
}

static size_t tile_place(int r, int k, int i)
{
    return ((size_t)(i / TILE) * r + k) * TILE + i % TILE;
}

static void block_model(Block *b)
{
    for (int patch = 0; patch < b->patches; patch++) {
        int r = b->count[patch], first = b->first[patch];
        for (int k = 0; k < r; k++) {
            const int16_t *space = b->space + (size_t)(first + k) * PATCH_PIXELS;
            double norm = 0;
            for (int i = 0; i < PATCH_PIXELS; i++) {
                norm += (double)space[i] * space[i];
                b->u[(size_t)first * PATCH_PIXELS + tile_place(r, k, i)] = space[i] * b->unit;
            }
            b->shrink[first + k] = norm > 0 ? (float)(1 / sqrt(norm)) : 0;
        }
    }
}

static void subtract_part(const float *q, int r, double (*restrict pair)[2])
{
    double dot[2] = {0};
    for (int i = 0; i < PATCH_PIXELS; i++) {
        dot[0] += pair[i][0] * q[tile_place(r, 0, i)];
        dot[1] += pair[i][1] * q[tile_place(r, 0, i)];
    }
    for (int i = 0; i < PATCH_PIXELS; i++) {
        pair[i][0] -= dot[0] * q[tile_place(r, 0, i)];
        pair[i][1] -= dot[1] * q[tile_place(r, 0, i)];
    }
}

static int block_projection(Block *b)
{
    b->q = malloc(((size_t)b->components * PATCH_PIXELS + 1) * sizeof *b->q);
    if (!b->q)
        return -1;
    for (int patch = 0; patch < b->patches; patch++) {
        int r = b->count[patch], used = 0;
        const int16_t *space = b->space + (size_t)b->first[patch] * PATCH_PIXELS;
        float *q = b->q + (size_t)b->first[patch] * PATCH_PIXELS;
        double pair[PATCH_PIXELS][2];
        for (int i = 0; i < PATCH_PIXELS && r; i++)
            pair[i][1] = space[i];
        for (int k = 0; k < r; k++, space += PATCH_PIXELS) {
            double norm = 0, left = 0;
            for (int i = 0; i < PATCH_PIXELS; i++) {
                norm += (double)space[i] * space[i];
                pair[i][0] = pair[i][1];
                pair[i][1] = 0;
            }
            if (k)
                subtract_part(q + (size_t)(k - 1) * TILE, r, pair);
            for (int i = 0; i < PATCH_PIXELS && k + 1 < r; i++)
                pair[i][1] = space[PATCH_PIXELS + i];
            for (int j = 0; j < k; j++)
                subtract_part(q + (size_t)j * TILE, r, pair);
            for (int i = 0; i < PATCH_PIXELS; i++)
                left += pair[i][0] * pair[i][0];
            double inverse = left > 1e-6 * norm ? 1 / sqrt(left) : 0;
            used += inverse > 0;
            for (int i = 0; i < PATCH_PIXELS; i++)
                q[tile_place(r, k, i)] = (float)(pair[i][0] * inverse);
        }
        for (int band = 0; band < BANDS; band++) {
            double part = b->live[patch] ? (double)used / b->live[patch] : 0;
            double rest = 1 - part * (1 - b->share[band] / 65535.);
            b->left[patch * BANDS + band] = (float)(1 / sqrt(rest > 1e-6 ? rest : 1e-6));
        }
    }
    return 0;
}

static void block_curve(Block *b, int band)
{
    curve_set(&b->curve[band], b->point[band], (double)band_frames(b, band) * (b->pixels - b->still_count));
}

static void put_filter(Buffer *o, const Block *b, const Filter *f)
{
    for (int k = 0; k < b->columns; k++) {
        for (int j = 0; j < ORDER; j++)
            put16(o, f->x[k][j]);
        put_float(o, f->gain[k]);
    }
    for (int j = 0; j < ORDER; j++)
        put16(o, f->y[j]);
}

static void get_filter(Reader *r, const Block *b, Filter *f)
{
    for (int k = 0; k < b->columns; k++) {
        for (int j = 0; j < ORDER; j++)
            f->x[k][j] = (int16_t)get16(r);
        f->gain[k] = get_float(r);
    }
    for (int j = 0; j < ORDER; j++)
        f->y[j] = (int16_t)get16(r);
}

static void put_model(Buffer *o, const Block *b)
{
    put_float(o, b->unit);
    for (int p = 0; p < b->patches; p++)
        put_number(o, b->count[p]);
    if (b->components) {
        put_smaller(o, b->time, b->frames, 1, b->components);
        put_smaller(o, b->space, b->components, PATCH, PATCH);
    }
}

static void put_block(Buffer *o, const Block *b, const Buffer *model)
{
    put_bytes(o, &(uint8_t){NBL_BLOCK | b->flags}, 1);
    put32(o, b->seed);
    put32(o, b->frames);
    for (int i = 0; i < BANDS - 1; i++)
        put_float(o, b->step[i]);
    for (int i = 0; i < BANDS; i++)
        put16(o, b->share[i]);
    for (int band = 0; band < BANDS; band++)
        for (int i = 0; band_frames(b, band) && i < POINTS; i++) {
            int32_t v = b->point[band][i];
            put_number(o, i ? v - b->point[band][i - 1] : v < 0 ? -2 * v - 1 : 2 * v);
        }
    put_filter(o, b, &b->filter[0]);
    put_filter(o, b, &b->filter[1]);
    put_float(o, b->mean_step);
    put32(o, b->mean_first);
    put_movie(o, b->level, 1, b->height, b->width);
    put_movie(o, b->mean_code, 1, b->height, b->width);
    if (b->still_count)
        put_movie(o, b->still_value, 1, 1, b->still_count);
    put_bytes(o, model->data, model->size);
}

static int get_block(NblDecoder *d, const uint8_t *packet, size_t size)
{
    Block *b = &d->b;
    Reader r = {packet + 1, packet + size, d, 0};
    b->flags = packet[0] & (LINEAR | NO_PROJECTION);
    b->seed = get32(&r);
    uint32_t frames = get32(&r);
    if (r.failed || !frames || frames > FRAMES_MAX)
        return -1;
    b->frames = frames;
    for (int i = 0; i < BANDS - 1; i++) {
        b->step[i] = get_float(&r);
        if (!(b->step[i] >= 1.f / 64 && b->step[i] <= 65536))
            return -1;
    }
    for (int i = 0; i < BANDS; i++)
        b->share[i] = get16(&r);
    for (int band = 0; band < BANDS; band++) {
        int64_t v = 0;
        for (int i = 0; band_frames(b, band) && i < POINTS; i++) {
            uint32_t n = get_number(&r);
            v = i ? v + n : n & 1 ? -(int64_t)(n / 2) - 1 : n / 2;
            if (v < -POINT_MAX || v > POINT_MAX)
                return -1;
            b->point[band][i] = (int32_t)v;
        }
    }
    get_filter(&r, b, &b->filter[0]);
    get_filter(&r, b, &b->filter[1]);
    b->mean_step = get_float(&r);
    b->mean_first = (int32_t)get32(&r);
    get_movie(&r, b->level, 1, b->height, b->width);
    get_movie(&r, b->mean_code, 1, b->height, b->width);
    if (r.failed || block_images(b))
        return -1;
    if (b->still_count)
        get_movie(&r, b->still_value, 1, 1, b->still_count);
    for (int i = 0, k = 0; k < b->still_count; i++)
        if (b->still[i])
            b->mean[i] = sample(b, b->still_value[k++]);
    b->unit = get_float(&r);
    for (int p = 0; p < b->patches; p++) {
        uint32_t n = get_number(&r);
        if (r.failed || n > PATCH_PIXELS)
            return -1;
        b->count[p] = n;
    }
    if (block_first(b))
        return -1;
    if (b->components) {
        get_smaller(&r, b->time, b->frames, 1, b->components);
        get_smaller(&r, b->space, b->components, PATCH, PATCH);
    }
    if (r.failed || r.at != r.end)
        return -1;
    block_model(b);
    if (!(b->flags & NO_PROJECTION) && block_projection(b))
        return -1;
    for (int band = 0; band < BANDS; band++)
        if (band_frames(b, band) && b->pixels > b->still_count) {
            block_curve(b, band);
            table_frequencies(&b->table[band], &b->curve[band], band_step(b, band));
            table_values(&b->table[band], &b->curve[band], band_step(b, band), b->flags);
        }
    return 0;
}

static int size_ok(int64_t height, int64_t width)
{
    return height > 0 && width > 0 && height <= 1 << 24 && width <= 1 << 24 && height * width <= 1 << 24;
}

static int block_new(Block *b, int height, int width, int is_signed)
{
    if (!size_ok(height, width))
        return -1;
    size_t n = (size_t)height * width;
    b->height = height, b->width = width, b->pixels = n;
    b->columns = (width + PATCH - 1) / PATCH;
    b->stride = (size_t)(b->columns * PATCH + ORDER) * G;
    b->patches = (height + PATCH - 1) / PATCH * b->columns;
    b->sign_flip = is_signed ? 0x8000 : 0;
    b->level = malloc(n * sizeof *b->level);
    b->mean_code = malloc(n * sizeof *b->mean_code);
    b->still_value = malloc(n * sizeof *b->still_value);
    b->still = malloc(n);
    b->sd = malloc(n * sizeof *b->sd);
    b->mean = malloc(n * sizeof *b->mean);
    b->table = malloc(BANDS * sizeof *b->table);
    b->count = calloc(b->patches, sizeof *b->count);
    b->first = calloc(b->patches, sizeof *b->first);
    b->live = calloc(b->patches, sizeof *b->live);
    b->left = malloc(b->patches * BANDS * sizeof *b->left);
    b->plane = calloc((strip_rows(b, 0) + 2 * ORDER) * b->stride, sizeof *b->plane);
    int ok = b->level && b->mean_code && b->still_value && b->still && b->sd && b->mean && b->table && b->count &&
             b->first && b->live && b->left && b->plane;
    for (int i = 0; i < 2; i++) {
        b->filter[i].x = calloc(b->columns, sizeof *b->filter[i].x);
        b->filter[i].gain = calloc(b->columns, sizeof *b->filter[i].gain);
        b->above[i] = malloc(ORDER * b->stride * sizeof *b->above[i]);
        ok = ok && b->filter[i].x && b->filter[i].gain && b->above[i];
    }
    return ok ? 0 : -1;
}

static void block_free(Block *b)
{
    void *all[] = {b->level, b->mean_code, b->still_value, b->still, b->sd,   b->mean, b->table, b->count, b->first,
                   b->live,  b->left,      b->time,        b->space, b->shrink, b->u,    b->q,     b->filter[0].x,
                   b->filter[1].x, b->filter[0].gain, b->filter[1].gain, b->plane, b->above[0], b->above[1]};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        free(all[i]);
}

static uint64_t first_state(int states)
{
    return states == 1 ? RANS_FIRST : RANS_LOW;
}

static int first_states(NblDecoder *d, const uint8_t *in, const uint8_t *end, int states)
{
    memset(d->state, 0, sizeof d->state);
    if (states == 1) {
        if (end - in < STATE_BYTES_MIN)
            return -1;
        int bytes = STATE_BYTES_MIN + (end - in - STATE_BYTES_MIN) % 4;
        for (int k = 0; k < bytes; k++)
            d->state[0] |= (uint64_t)*in++ << 8 * k;
    } else {
        if (end - in < 8 * STATES || (end - in) % 4)
            return -1;
        for (int k = 0; k < STATES; k++, in += 8)
            d->state[k] = read32(in) | (uint64_t)read32(in + 4) << 32;
    }
    d->in = in, d->end = end;
    return 0;
}

static inline float next_value(const Block *b, int band, int j, uint64_t *state, const uint8_t **in, const uint8_t *end)
{
    const Table *t = &b->table[band];
    uint32_t slot = *state & ((1 << FREQ_BITS) - 1);
    const Symbol *symbol = &t->symbol[j][t->look[j][slot >> (FREQ_BITS - LOOK_BITS)]];
    while (slot - symbol->start >= symbol->size)
        symbol++;
    *state = symbol->size * (*state >> FREQ_BITS) + slot - symbol->start;
    rans_refill(state, in, end);
    if (symbol < &t->symbol[j][t->known])
        return symbol->value;
    uint32_t number = *state & 65535;
    *state >>= 16;
    rans_refill(state, in, end);
    number |= (uint32_t)(*state & 65535) << 16;
    *state >>= 16;
    rans_refill(state, in, end);
    return (float)decoded_value(&b->curve[band], (int32_t)number, j, band_step(b, band), b->flags);
}

static inline void decode_strip(NblDecoder *d, int n, int y0, int rows, int states)
{
    const Block *b = &d->b;
    const uint8_t *in = d->in, *end = d->end, *band = BAND_OF[n < G];
    uint64_t s[STATES], seed = group_seed(b, d->groups);
    memcpy(s, d->state, sizeof s);
    for (int y = 0; y < rows; y++) {
        float *p = plane_row(b, y);
        const uint8_t *offset = d->offset, *still = b->still + (size_t)(y0 + y) * b->width;
        memset(p, 0, b->width * G * sizeof *p);
        offsets(seed, (uint64_t)(y0 + y) * b->width * G, (size_t)b->width * G, d->offset);
        for (int x = 0; x < b->width; x++, p += G, offset += G) {
            if (still[x])
                continue;
            if (n == G && states == STATES)
                for (int c = 0; c < G; c += STATES) {
                    p[c] = next_value(b, band[c], offset[c], &s[0], &in, end);
                    p[c + 1] = next_value(b, band[c + 1], offset[c + 1], &s[1], &in, end);
                    p[c + 2] = next_value(b, band[c + 2], offset[c + 2], &s[2], &in, end);
                    p[c + 3] = next_value(b, band[c + 3], offset[c + 3], &s[3], &in, end);
                }
            else
                for (int c = 0; c < n; c++)
                    p[c] = next_value(b, band[c], offset[c], &s[c % states], &in, end);
        }
    }
    d->in = in;
    memcpy(d->state, s, sizeof s);
}

static void write_strip(const Block *b, int n, int y0, int rows, uint16_t *frames)
{
    float low = b->sign_flip ? -32768 : 0;
    for (int y = 0; y < rows; y++) {
        const float *p = plane_row(b, y);
        for (int i = (y0 + y) * b->width, end = i + b->width; i < end; i++, p += G) {
            float sd = b->sd[i], mean = b->mean[i] - low;
            int32_t out[G];
            for (int c = 0; c < G; c++) {
                float v = p[c] * sd + mean;
                v = v > 0 ? v : 0;
                v = v < 65535 ? v : 65535;
                out[c] = (int32_t)(v + .5f);
            }
            for (int c = 0; c < n; c++)
                frames[(size_t)c * b->pixels + i] = out[c] ^ b->sign_flip;
        }
    }
}

int nbl_decode(NblDecoder *d, const uint8_t *packet, size_t size, uint16_t *frames)
{
    Block *b = &d->b;
    d->last_error = NBL_ERROR;
    if (check_crc(d->header, packet, &size, NBL_CRC)) {
        d->groups = -1;
        d->last_error = NBL_BAD_CRC;
        return -1;
    }
    int flags = size ? packet[0] & ~NBL_CRC : 0;
    if (flags & NBL_BLOCK && flags <= (NBL_BLOCK | LINEAR | NO_PROJECTION)) {
        d->groups = get_block(d, packet, size) ? -1 : 0;
        if (!d->groups)
            d->last_error = NBL_OK;
        return d->groups;
    }
    int group = d->groups, at[G], states = b->pixels < STATES_FROM ? 1 : STATES;
    if (group < 0 || !size || flags || group * G >= b->frames || first_states(d, packet + 1, packet + size, states)) {
        d->groups = -1;
        return -1;
    }
    int n = group_frames(b, group, at);
    for (int y0 = 0; y0 < b->height; y0 += PATCH) {
        int rows = strip_rows(b, y0);
        if (states == 1)
            decode_strip(d, n, y0, rows, 1);
        else if (n == G)
            decode_strip(d, G, y0, rows, STATES);
        else
            decode_strip(d, n, y0, rows, STATES);
        unfilter(b, &b->filter[1], y0, rows, b->above[1]);
        if (!(b->flags & NO_PROJECTION))
            project(b, n < G, y0, rows);
        if (n == G)
            haar(b, rows, 1);
        add_model(b, at, NULL, n, 1, y0, rows);
        unfilter(b, &b->filter[0], y0, rows, b->above[0]);
        write_strip(b, n, y0, rows, frames);
    }
    int bad = d->in != d->end;
    for (int k = 0; k < states; k++)
        bad |= d->state[k] != first_state(states);
    d->groups = bad ? -1 : group + 1;
    if (!bad)
        d->last_error = NBL_OK;
    return bad ? -1 : n;
}

int nbl_frames_left(const NblDecoder *d)
{
    return d->groups < 0 || d->groups * G >= d->b.frames ? 0 : d->b.frames - d->groups * G;
}

void nbl_write_header(uint8_t header[NBL_HEADER_SIZE], int height, int width, int is_signed)
{
    nbc_write_header(header, height, width, is_signed);
    memcpy(header, "NBL1", 4);
}

int nbl_read_header(const uint8_t header[NBL_HEADER_SIZE], int *height, int *width, int *is_signed)
{
    uint8_t h[NBC_HEADER_SIZE];
    memcpy(h, header, sizeof h);
    memcpy(h, "NBC3", 4);
    return memcmp(header, "NBL1", 4) ? -1 : nbc_read_header(h, height, width, is_signed);
}

NblDecoder *nbl_decoder_new(int height, int width, int is_signed)
{
    uint8_t header[NBL_HEADER_SIZE];
    nbl_write_header(header, height, width, is_signed);
    return nbl_decoder_from_header(header);
}

int nbl_decoder_last_error(const NblDecoder *d)
{
    return d->last_error;
}

NblDecoder *nbl_decoder_from_header(const uint8_t header[NBL_HEADER_SIZE])
{
    int height, width, is_signed;
    if (nbl_read_header(header, &height, &width, &is_signed))
        return NULL;
    NblDecoder *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    d->groups = -1;
    if (block_new(&d->b, height, width, is_signed) || !(d->offset = malloc((size_t)width * G))) {
        nbl_decoder_free(d);
        return NULL;
    }
    memcpy(d->header, header, sizeof d->header);
    return d;
}

void nbl_decoder_free(NblDecoder *d)
{
    if (!d)
        return;
    block_free(&d->b);
    free(d->offset);
    free(d);
}

#define HISTOGRAM_HALF (1 << 19)
#define FRAMES_MIN 16
#define PICKS 256
#define EDGE_MARGIN 1.02
#define UNIT_GROWTH 1.15f
#define MODEL_PART 3
#define MODEL_BYTES_MAX (1 << 27)
#define WHOLE_MAX 32767
#define SCALE_MIN .2
#define SCALE_MAX 40.
#define SCALE_GROWTH 1.002
#define CODE_BYTES_MAX 7
#define NUMBER_MAX (float)(1 << 30)
#define EXTRA_BYTES_ONE_STATE 3.5
#define EXTRA_BYTES_MANY_STATES (1 + 6 * STATES)
#define LANCZOS_FIRST 24
#define LANCZOS_EVERY 8
#define GRAM_ROWS 32
#define GRAM_COLUMNS 128
#define TURNS_KEPT 8
#define TURN_ROWS 32
#define VECTORS 16
#define VECTOR_ROWS 64

static const float BAND_STEP[BANDS - 1] = {1.7f, 2.3f, 3.4f, 4.8f};

typedef struct {
    int patch, pieces;
    double strength;
    float *time, *space;
} Component;

typedef struct {
    uint32_t count[2 * HISTOGRAM_HALF];
    float low, high;
} Histogram;

typedef struct {
    double number, sum, square;
} Below;

struct NblEncoder {
    Block b;
    NblRead read;
    void *source;
    int unread;
    uint16_t *rows;
    float *inverse_sd;
    uint8_t *offset, *code;
    uint16_t *symbol;
    int32_t *escaped;
    Component *component;
    int found, room;
    Below *below[BANDS];
    int first_bin[BANDS], bins[BANDS];
    Buffer out;
    size_t *packet_end;
};

static int measure_pixels(NblEncoder *e)
{
    Block *b = &e->b;
    int n = b->pixels, live = 0, seen[8 * 17 + 1] = {0};
    double *change = calloc(n, sizeof *change), *sum = calloc(n, sizeof *sum), low = 65535, high = -32768;
    uint16_t *frame = calloc(2 * (size_t)n, sizeof *frame);
    uint64_t hash = 0;
    if (!change || !sum || !frame) {
        free(change), free(sum), free(frame);
        return -1;
    }
    for (int t = 0; t < b->frames; t++) {
        uint16_t *now = frame + (size_t)(t % 2) * n;
        const uint16_t *last = frame + (size_t)(1 - t % 2) * n;
        e->unread |= e->read(e->source, t, 0, b->height, now);
        for (int i = 0; i < n; i++)
            hash = (hash ^ now[i]) * 0x9E3779B97F4A7C15u;
        for (int i = 0; i < n; i++)
            sum[i] += sample(b, now[i]);
        for (int i = 0; i < n && t; i++) {
            float d = sample(b, now[i]) - sample(b, last[i]);
            change[i] += d * d;
        }
    }
    b->seed = hash >> 32;
    int still = 0;
    for (int i = 0; i < n; i++) {
        if (!change[i]) {
            b->level[i] = STILL_LEVEL;
            b->still_value[still++] = frame[i];
            continue;
        }
        b->level[i] = (int16_t)rint(8 * log2(fmax(sqrt(change[i] / (b->frames - 1) / 2), .25)));
        seen[b->level[i] - STILL_LEVEL > 8 * 17 ? 8 * 17 : b->level[i] - STILL_LEVEL]++;
        live++;
        sum[i] /= b->frames;
        low = fmin(low, sum[i]), high = fmax(high, sum[i]);
    }
    int middle = 0;
    for (int below = 0; live && (below += seen[middle]) <= live / 2;)
        middle++;
    b->mean_step = fmaxf(level_sd(middle + STILL_LEVEL) / 8, (float)((high - low) / 65000));
    b->mean_first = live ? (int32_t)rint(low / b->mean_step) : 0;
    for (int i = 0; i < n; i++)
        b->mean_code[i] = b->level[i] != STILL_LEVEL ? (uint16_t)(rint(sum[i] / b->mean_step) - b->mean_first)
                                               : i ? b->mean_code[i - 1] : 0;
    free(change), free(sum), free(frame);
    block_images(b);
    for (int i = 0; i < n; i++)
        e->inverse_sd[i] = b->still[i] ? 0 : 1 / b->sd[i];
    return 0;
}

static const uint16_t *read_rows(NblEncoder *e, int place, int frame, int y0, int rows)
{
    uint16_t *to = e->rows + (size_t)place * (strip_rows(&e->b, 0) + ORDER) * e->b.width;
    e->unread |= e->read(e->source, frame, y0, rows, to);
    return to;
}

static void load(NblEncoder *e, const int *at, const int *less, int n, int y0, int rows)
{
    const Block *b = &e->b;
    int flip = b->sign_flip;
    const uint16_t *from[G] = {0}, *minus[G] = {0};
    for (int c = 0; c < G; c++) {
        from[c] = c < n ? read_rows(e, c, at[c], y0, rows) : from[0];
        if (less)
            minus[c] = c >= n ? minus[0] : c && less[c] == at[c - 1] ? from[c - 1] : read_rows(e, G + c, less[c], y0, rows);
    }
    for (int y = 0; y < rows; y++) {
        float *p = plane_row(b, y);
        for (int x = y * b->width, i = y0 * b->width + x, end = x + b->width; x < end; x++, i++, p += G) {
            float v[G], scale = e->inverse_sd[i] * (less ? HALF_ROOT : 1), mean = less ? 0 : b->mean[i];
            if (less)
                for (int c = 0; c < G; c++)
                    v[c] = (float)((from[c][x] ^ flip) - (minus[c][x] ^ flip));
            else
                for (int c = 0; c < G; c++)
                    v[c] = (float)((from[c][x] ^ flip) - flip);
            for (int c = 0; c < G; c++)
                p[c] = (v[c] - mean) * scale;
        }
    }
    if (n < G)
        for (int y = 0; y < rows; y++) {
            float *p = plane_row(b, y);
            for (int x = 0; x < b->width; x++, p += G)
                for (int c = n; c < G; c++)
                    p[c] = 0;
        }
}

static void whitening_taps(const double *sum, const double *number, int16_t code[ORDER])
{
    double r[ORDER + 1], a[ORDER + 1] = {1}, error;
    memset(code, 0, ORDER * sizeof *code);
    for (int j = 0; j <= ORDER; j++) {
        if (!number[j] || !sum[0])
            return;
        r[j] = sum[j] / number[j];
    }
    error = r[0];
    for (int n = 1; n <= ORDER; n++) {
        double k = 0, old[ORDER + 1];
        for (int j = 0; j < n; j++)
            k -= a[j] * r[n - j];
        k /= error;
        if (!(fabs(k) < 1))
            return;
        memcpy(old, a, sizeof old);
        for (int j = 1; j <= n; j++)
            a[j] = old[j] + k * old[n - j];
        error *= 1 - k * k;
    }
    for (int j = 0; j < ORDER; j++)
        code[j] = (int16_t)rint(a[j + 1] * 4096);
}

ALSO_FOR_AVX2 static float float_dot(const float *restrict p, const float *restrict q, int count)
{
    float s[16] = {0}, sum = 0;
    int i = 0;
    for (; i + 16 <= count; i += 16)
        for (int c = 0; c < 16; c++)
            s[c] += p[i + c] * q[i + c];
    for (; i < count; i++)
        s[i % 16] += p[i] * q[i];
    for (int c = 0; c < 16; c++)
        sum += s[c];
    return sum;
}

static int fit_filter(NblEncoder *e, int which)
{
    Block *b = &e->b;
    Filter *f = &b->filter[which];
    int every = (b->frames - 1) / PICKS > 1 ? (b->frames - 1) / PICKS : 1;
    double (*sum)[ORDER + 1] = calloc(2 * (b->columns + 1), sizeof *sum), (*pairs)[ORDER + 1] = sum + b->columns + 1;
    double *power = calloc(2 * b->columns, sizeof *power), *live = power + b->columns;
    if (!sum || !power) {
        free(sum), free(power);
        return -1;
    }
    int place = b->columns;
    for (int y = 0, i = 0; y < b->height; y++)
        for (int x = 0; x < b->width; x++, i++) {
            if (b->still[i])
                continue;
            live[x / PATCH]++;
            for (int j = 0; j <= ORDER; j++) {
                pairs[x / PATCH][j] += x % PATCH + j < PATCH && x + j < b->width && !b->still[i + j];
                pairs[place][j] += y + j < b->height && !b->still[i + (size_t)j * b->width];
            }
        }
    for (int pass = 0; pass < 3; pass++) {
        for (int t = 0; t < b->frames - 1;) {
            int at[G], less[G], n = 0;
            for (; n < G && t < b->frames - 1; n++, t += every)
                at[n] = t + 1, less[n] = t;
            for (int y0 = 0; y0 < b->height; y0 += PATCH) {
                int rows = strip_rows(b, y0);
                load(e, at, less, n, y0, rows);
                if (which) {
                    apply_filter(b, 0, y0, rows);
                    add_model(b, at, less, n, -HALF_ROOT, y0, rows);
                }
                if (pass == 2)
                    apply_filter(b, which, y0, rows);
                if (pass == 1) {
                    filter_x(b, f, y0, rows);
                    get_rows_above(b, y0, b->above[which]);
                    keep_last_rows(b, rows, b->above[which]);
                }
                for (int y = 0; y < rows; y++) {
                    const float *p = plane_row(b, y);
                    for (int k = 0; k < b->columns; k++) {
                        const float *q = p + k * PATCH * G;
                        int width = b->width - k * PATCH < PATCH ? b->width - k * PATCH : PATCH;
                        if (pass == 2)
                            power[k] += float_dot(q, q, width * G);
                        for (int j = 0; j <= ORDER; j++) {
                            if (!pass && width > ORDER)
                                sum[k][j] += float_dot(q, q + j * G, (width - j) * G);
                            if (pass == 1 && y0 + y >= j)
                                sum[place][j] += float_dot(q, q - j * b->stride, width * G);
                        }
                    }
                }
            }
        }
        for (int k = 0; !pass && k < b->columns; k++)
            whitening_taps(sum[k], pairs[k], f->x[k]);
        if (pass == 1)
            whitening_taps(sum[place], pairs[place], f->y);
        for (int k = 0; k < b->columns; k++) {
            double number = live[k] * ((b->frames - 2) / every + 1);
            f->gain[k] = pass == 2 && power[k] > 0 ? (float)sqrt(power[k] / number) : 1;
        }
    }
    free(sum), free(power);
    return 0;
}

ALSO_FOR_AVX2 static void gram(const float *restrict m, int len, int n, float *restrict c)
{
    float part[GRAM_ROWS][GRAM_COLUMNS];
    memset(c, 0, (size_t)n * n * sizeof *c);
    for (int from = 0; from < len; from += GRAM_ROWS)
        for (int left = 0; left < n; left += GRAM_COLUMNS) {
            const float *restrict r = m + (size_t)from * n;
            int rows = len - from < GRAM_ROWS ? (len - from + 7) / 8 * 8 : GRAM_ROWS;
            int width = n - left < GRAM_COLUMNS ? n - left : GRAM_COLUMNS;
            for (int k = 0; k < rows; k++)
                memcpy(part[k], r + (size_t)k * n + left, width * sizeof *r);
            for (int i = left; i < n; i++) {
                int count = i - left + 1 < width ? i - left + 1 : width;
                for (int k = 0; k < rows; k += 8) {
                    float a[8], *restrict to = c + (size_t)i * n + left;
                    const float (*restrict p)[GRAM_COLUMNS] = part + k;
                    for (int j = 0; j < 8; j++)
                        a[j] = r[(size_t)(k + j) * n + i];
                    for (int j = 0; j < count; j++)
                        to[j] += a[0] * p[0][j] + a[1] * p[1][j] + a[2] * p[2][j] + a[3] * p[3][j] +
                                 a[4] * p[4][j] + a[5] * p[5][j] + a[6] * p[6][j] + a[7] * p[7][j];
                }
            }
        }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < i; j++)
            c[(size_t)j * n + i] = c[(size_t)i * n + j];
}

ALSO_FOR_AVX2 static void multiply(const float *restrict m, const double *restrict v, int n, double *restrict to)
{
    memset(to, 0, n * sizeof *to);
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++)
            to[j] += v[i] * m[(size_t)i * n + j];
}

static double dot(const double *restrict a, const double *restrict b, int n)
{
    double s[4] = {0};
    int i = 0;
    for (; i + 4 <= n; i += 4)
        for (int c = 0; c < 4; c++)
            s[c] += a[i + c] * b[i + c];
    for (; i < n; i++)
        s[0] += a[i] * b[i];
    return s[0] + s[1] + s[2] + s[3];
}

ALSO_FOR_AVX2 static void add_scaled(double *restrict a, const double *restrict b, double scale, int n)
{
    for (int i = 0; i < n; i++)
        a[i] += scale * b[i];
}

ALSO_FOR_AVX2 static double add_scaled_and_dot(double *restrict a, const double *restrict b, double scale, const double *restrict next, int n)
{
    double s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        double a0 = a[i] + scale * b[i], a1 = a[i + 1] + scale * b[i + 1];
        double a2 = a[i + 2] + scale * b[i + 2], a3 = a[i + 3] + scale * b[i + 3];
        a[i] = a0, a[i + 1] = a1, a[i + 2] = a2, a[i + 3] = a3;
        s0 += a0 * next[i], s1 += a1 * next[i + 1], s2 += a2 * next[i + 2], s3 += a3 * next[i + 3];
    }
    for (; i < n; i++) {
        a[i] += scale * b[i];
        s0 += a[i] * next[i];
    }
    return s0 + s1 + s2 + s3;
}

typedef struct {
    int column;
    double s, c;
} Turn;

static int ql_round(double *d, double *e, int n, int l, Turn *turn)
{
    int m = l, turns = 0;
    while (m < n - 1 && fabs(e[m]) > DBL_EPSILON * (fabs(d[m]) + fabs(d[m + 1])))
        m++;
    if (m == l)
        return -1;
    double g = (d[l + 1] - d[l]) / (2 * e[l]), r = sqrt(g * g + 1), s = 1, c = 1, p = 0;
    g = d[m] - d[l] + e[l] / (g + (g < 0 ? -r : r));
    for (int i = m - 1; i >= l; i--) {
        double f = s * e[i], h = c * e[i];
        e[i + 1] = r = sqrt(f * f + g * g);
        if (r == 0) {
            d[i + 1] -= p;
            e[m] = 0;
            return turns;
        }
        s = f / r, c = g / r;
        g = d[i + 1] - p;
        r = (d[i] - g) * s + 2 * c * h;
        p = s * r;
        d[i + 1] = g + p;
        g = c * r - h;
        turn[turns++] = (Turn){i, s, c};
    }
    d[l] -= p;
    e[l] = g;
    e[m] = 0;
    return turns;
}

ALSO_FOR_AVX2 static void apply_turns(double *z, int len, const Turn *turn, int turns)
{
    for (int from = 0; from < len; from += TURN_ROWS) {
        int rows = len - from < TURN_ROWS ? len - from : TURN_ROWS;
        for (int i = 0; i < turns; i++) {
            double *restrict a = z + (size_t)turn[i].column * len + from, *restrict b = a + len;
            double s = turn[i].s, c = turn[i].c;
            for (int k = 0; k < rows; k++) {
                double t = b[k];
                b[k] = s * a[k] + c * t;
                a[k] = c * a[k] - s * t;
            }
        }
    }
}

typedef struct {
    float *gram;
    double *basis, *z, *d, *e, *diagonal, *side, *w;
    Turn *turn;
} Solver;

static int is_settled(Solver *s, int steps, double edge)
{
    double last = s->side[steps - 1];
    memcpy(s->d, s->diagonal, steps * sizeof *s->d);
    memcpy(s->e, s->side, steps * sizeof *s->e);
    memset(s->z, 0, steps * sizeof *s->z);
    s->z[steps - 1] = 1;
    s->e[steps - 1] = 0;
    for (int l = 0; l < steps; l++) {
        for (int round = 0, turns; round < 60 && (turns = ql_round(s->d, s->e, steps, l, s->turn)) >= 0; round++)
            apply_turns(s->z, 1, s->turn, turns);
        double miss = fabs(last * s->z[l]);
        if (s->d[l] + miss > edge && miss > 1e-6 * s->d[l])
            return 0;
    }
    return 1;
}

static void solve_tridiagonal(Solver *s, int steps)
{
    int kept = 0;
    memcpy(s->d, s->diagonal, steps * sizeof *s->d);
    memcpy(s->e, s->side, steps * sizeof *s->e);
    memset(s->z, 0, (size_t)steps * steps * sizeof *s->z);
    for (int i = 0; i < steps; i++)
        s->z[(size_t)i * steps + i] = 1;
    s->e[steps - 1] = 0;
    for (int l = 0; l < steps; l++)
        for (int round = 0, turns; round < 60 && (turns = ql_round(s->d, s->e, steps, l, s->turn + kept)) >= 0; round++) {
            kept += turns;
            if (kept > (TURNS_KEPT - 1) * steps) {
                apply_turns(s->z, steps, s->turn, kept);
                kept = 0;
            }
        }
    apply_turns(s->z, steps, s->turn, kept);
}

static int strongest_eigenvectors(Solver *s, int n, double edge, int *steps_taken)
{
    double *q = s->basis, *w = s->w;
    uint32_t seed = 1;
    int steps = 0, settled = 0;
    for (int i = 0; i < n; i++) {
        seed = seed * 1664525 + 1013904223;
        q[i] = (seed >> 8) / 16777216. - .5;
    }
    double norm = 1 / sqrt(dot(q, q, n));
    for (int i = 0; i < n; i++)
        q[i] *= norm;
    while (steps < n) {
        double *now = q + (size_t)steps * n;
        multiply(s->gram, now, n, w);
        double along = s->diagonal[steps] = dot(w, now, n);
        for (int twice = 0; twice < 2; twice++)
            for (int j = steps; j >= 0; j--) {
                const double *next = q + (size_t)(j ? j - 1 : steps) * n;
                along = add_scaled_and_dot(w, q + (size_t)j * n, -along, next, n);
            }
        double left = s->side[steps++] = sqrt(dot(w, w, n));
        if (left < 1e-9 * edge || steps == n)
            break;
        for (int i = 0; i < n; i++)
            now[n + i] = w[i] / left;
        if (steps >= LANCZOS_FIRST + LANCZOS_EVERY && steps % (2 * LANCZOS_EVERY) == 0) {
            settled = is_settled(s, steps, edge);
            if (settled && is_settled(s, steps - LANCZOS_EVERY, edge))
                break;
        } else if (settled && steps % LANCZOS_EVERY == 0) {
            if (is_settled(s, steps, edge))
                break;
            settled = 0;
        }
    }
    solve_tridiagonal(s, steps);
    *steps_taken = steps;
    int found = 0;
    for (;;) {
        int best = -1;
        for (int i = 0; i < steps; i++)
            if (s->d[i] > edge && (best < 0 || s->d[i] > s->d[best]))
                best = i;
        if (best < 0)
            return found;
        s->e[found] = s->d[best];
        s->diagonal[found++] = best;
        s->d[best] = 0;
    }
}

static int solver_new(Solver *s, int n)
{
    size_t square = (size_t)n * n;
    s->gram = malloc(square * sizeof *s->gram);
    s->basis = malloc(2 * square * sizeof *s->basis);
    s->d = malloc((4 + VECTORS) * (size_t)n * sizeof *s->d);
    s->turn = malloc(TURNS_KEPT * (size_t)n * sizeof *s->turn);
    if (!s->gram || !s->basis || !s->d || !s->turn)
        return -1;
    s->z = s->basis + square;
    s->e = s->d + n, s->diagonal = s->e + n, s->side = s->diagonal + n, s->w = s->side + n;
    return 0;
}

static void solver_free(Solver *s)
{
    free(s->gram), free(s->basis), free(s->d), free(s->turn);
}

static void forget_components(NblEncoder *e)
{
    for (int i = 0; i < e->found; i++)
        free(e->component[i].time);
    e->found = 0;
}

static Component *new_component(NblEncoder *e)
{
    if (e->found == e->room) {
        int room = 2 * e->room + 64;
        Component *more = realloc(e->component, room * sizeof *more);
        if (!more)
            return NULL;
        e->component = more, e->room = room;
    }
    Component *c = &e->component[e->found];
    c->time = calloc((size_t)e->b.frames + PATCH_PIXELS, sizeof *c->time);
    if (!c->time)
        return NULL;
    c->space = c->time + e->b.frames;
    e->found++;
    return c;
}

static int patch_components(NblEncoder *e, Solver *s, const float *movie, int patch, int pixels)
{
    int frames = e->b.frames, by_pixel = frames <= pixels;
    int n = by_pixel ? frames : pixels, len = by_pixel ? pixels : frames;
    double side = sqrt(frames) + sqrt(e->b.live[patch]), edge = side * side * EDGE_MARGIN;
    gram(movie, len, n, s->gram);
    int steps, found = strongest_eigenvectors(s, n, edge, &steps), before = e->found;
    for (int i = 0; i < found; i++) {
        Component *c = new_component(e);
        if (!c)
            return -1;
        c->patch = patch;
        c->strength = s->e[i] / edge;
    }
    Component *component = e->component + before;
    for (int from = 0; from < found; from += VECTORS) {
        int count = found - from < VECTORS ? found - from : VECTORS;
        memset(s->w, 0, (size_t)count * n * sizeof *s->w);
        for (int part = 0; part < steps; part += LANCZOS_EVERY)
            for (int i = 0; i < count; i++) {
                const double *z = s->z + (size_t)s->diagonal[from + i] * steps;
                for (int j = part; j < steps && j < part + LANCZOS_EVERY; j++)
                    add_scaled(s->w + (size_t)i * n, s->basis + (size_t)j * n, z[j], n);
            }
        for (int i = 0; i < count; i++) {
            float *vector = by_pixel ? component[from + i].time : component[from + i].space;
            for (int j = 0; j < n; j++)
                vector[j] = (float)s->w[(size_t)i * n + j];
        }
    }
    for (int from = 0; from < len; from += VECTOR_ROWS)
        for (int i = 0; i < found; i++) {
            Component *c = component + i;
            const float *vector = by_pixel ? c->time : c->space;
            float *other = by_pixel ? c->space : c->time;
            for (int k = from; k < len && k < from + VECTOR_ROWS; k++)
                other[k] = float_dot(movie + (size_t)k * n, vector, n);
        }
    for (int i = 0; i < found && !by_pixel; i++) {
        float size = (float)sqrt(s->e[i]);
        for (int j = 0; j < frames; j++)
            component[i].time[j] /= size;
        for (int j = 0; j < pixels; j++)
            component[i].space[j] *= size;
    }
    return 0;
}

static int find_components(NblEncoder *e)
{
    const Block *b = &e->b;
    int frames = b->frames, most = PATCH * (b->height < PATCH ? b->height : PATCH);
    size_t patch_size = (size_t)(frames + 7) / 8 * 8 * most;
    float *movie = malloc(b->columns * patch_size * sizeof *movie);
    Solver s = {0};
    int bad = solver_new(&s, frames < most ? frames : most) || !movie;
    for (int y0 = 0; y0 < b->height && !bad; y0 += PATCH) {
        int above = y0 ? ORDER : 0, rows = strip_rows(b, y0), pixels = rows * PATCH;
        memset(movie, 0, b->columns * patch_size * sizeof *movie);
        for (int t = 0; t < frames; t += G) {
            int at[G], n = group_frames(b, t / G, at);
            load(e, at, NULL, n, y0 - above, rows + above);
            apply_filter(b, 0, y0 - above, rows + above);
            for (int y = 0; y < rows; y++) {
                const float *p = plane_row(b, y + above);
                for (int x = 0; x < b->width; x++, p += G) {
                    float *to = movie + x / PATCH * patch_size;
                    int i = y * PATCH + x % PATCH;
                    for (int c = 0; c < n; c++)
                        to[frames <= pixels ? (size_t)i * frames + t + c : (size_t)(t + c) * pixels + i] = p[c];
                }
            }
        }
        for (int k = 0; k < b->columns && !bad; k++) {
            int patch = y0 / PATCH * b->columns + k;
            bad = b->live[patch] && patch_components(e, &s, movie + k * patch_size, patch, pixels);
        }
    }
    solver_free(&s);
    free(movie);
    return bad ? -1 : 0;
}

static int16_t whole(double v)
{
    return (int16_t)rint(v < -WHOLE_MAX ? -WHOLE_MAX : v > WHOLE_MAX ? WHOLE_MAX : v);
}

static double largest(const float *v, int n)
{
    double most = 0;
    for (int i = 0; i < n; i++)
        most = fmax(most, fabs(v[i]));
    return most;
}

static int pieces_that_fit(const Component *c, int frames, float unit)
{
    double length = sqrt(float_dot(c->space, c->space, PATCH_PIXELS));
    double most = fmax(largest(c->space, PATCH_PIXELS), largest(c->time, frames) * length);
    return 1 + (int)fmin(most / unit / (WHOLE_MAX - 1), PATCH_PIXELS);
}

static int round_model(NblEncoder *e, float unit, size_t most, Buffer *model)
{
    Block *b = &e->b;
    b->unit = unit;
    memset(b->count, 0, b->patches * sizeof *b->count);
    for (int i = 0; i < e->found; i++) {
        Component *c = &e->component[i];
        int room = PATCH_PIXELS - b->count[c->patch];
        c->pieces = c->strength > (double)unit * unit ? pieces_that_fit(c, b->frames, unit) : 0;
        c->pieces = c->pieces < room ? c->pieces : room;
        b->count[c->patch] += c->pieces;
    }
    if (block_first(b))
        return -1;
    for (int i = 0, k = 0; i < e->found; i++) {
        const Component *c = &e->component[i];
        for (int piece = 0; piece < c->pieces; piece++, k++) {
            int16_t *space = b->space + (size_t)k * PATCH_PIXELS;
            double square = 0;
            for (int j = 0; j < PATCH_PIXELS; j++) {
                double v = (double)c->space[j] / unit / c->pieces;
                space[j] = whole(rint(v * (piece + 1)) - rint(v * piece));
                square += (double)space[j] * space[j];
            }
            for (int t = 0; t < b->frames; t++)
                b->time[(size_t)t * b->components + k] = whole(c->time[t] * sqrt(square));
        }
    }
    model->size = model->full = 0;
    model->most = b->components ? most : 0;
    put_model(model, b);
    return model->failed ? -1 : model->full;
}

static int load_bands(NblEncoder *e, int group, int y0, int rows)
{
    const Block *b = &e->b;
    int at[G], n = group_frames(b, group, at);
    load(e, at, NULL, n, y0, rows);
    apply_filter(b, 0, y0, rows);
    add_model(b, at, NULL, n, -1, y0, rows);
    apply_filter(b, 1, y0, rows);
    if (n == G)
        haar(b, rows, 0);
    return n;
}

static int32_t point_code(float v)
{
    double at = rint(v * 256.);
    return (int32_t)(at < -POINT_MAX ? -POINT_MAX : at > POINT_MAX ? POINT_MAX : at);
}

static void count_strip(NblEncoder *e, int group, int y0, Histogram *all)
{
    const Block *b = &e->b;
    int rows = strip_rows(b, y0), n = load_bands(e, group, y0, rows);
    float low[G], high[G];
    uint32_t *count[G];
    for (int c = 0; c < G; c++)
        low[c] = FLT_MAX, high[c] = -FLT_MAX, count[c] = all[BAND_OF[n < G][c]].count;
    for (int y = 0; y < rows; y++) {
        const float *p = plane_row(b, y);
        for (int i = (y0 + y) * b->width, end = i + b->width; i < end; i++, p += G) {
            int32_t bin[G];
            if (b->still[i])
                continue;
            for (int c = 0; c < G; c++) {
                float v = p[c] * 256 + HISTOGRAM_HALF;
                low[c] = p[c] < low[c] ? p[c] : low[c];
                high[c] = p[c] > high[c] ? p[c] : high[c];
                v = v > 0 ? v : 0;
                v = v < 2 * HISTOGRAM_HALF - 1 ? v + .5f : 2 * HISTOGRAM_HALF - 1;
                bin[c] = (int32_t)v;
            }
            for (int c = 0; c < n; c++)
                count[c][bin[c]]++;
        }
    }
    for (int c = 0; c < n; c++) {
        Histogram *h = &all[BAND_OF[n < G][c]];
        h->low = low[c] < h->low ? low[c] : h->low;
        h->high = high[c] > h->high ? high[c] : h->high;
    }
}

static int measure_bands(NblEncoder *e)
{
    Block *b = &e->b;
    Histogram *all = calloc(BANDS, sizeof *all);
    if (!all)
        return -1;
    for (int band = 0; band < BANDS; band++)
        all[band].low = FLT_MAX, all[band].high = -FLT_MAX;
    for (int group = 0; group * G < b->frames; group++)
        for (int y0 = 0; y0 < b->height; y0 += PATCH)
            count_strip(e, group, y0, all);
    int bad = 0;
    for (int band = 0; band < BANDS && !bad; band++) {
        const Histogram *h = &all[band];
        double total = (double)band_frames(b, band) * (b->pixels - b->still_count);
        free(e->below[band]);
        e->below[band] = NULL;
        memset(b->point[band], 0, sizeof b->point[band]);
        if (!total)
            continue;
        int first = 0, last = 2 * HISTOGRAM_HALF - 1;
        while (!h->count[first])
            first++;
        while (!h->count[last])
            last--;
        Below *below = e->below[band] = malloc((last - first + 2) * sizeof *below);
        bad = !below;
        if (bad)
            break;
        e->first_bin[band] = first - HISTOGRAM_HALF, e->bins[band] = last - first + 1;
        int32_t *point = b->point[band];
        below[0] = (Below){0};
        for (int k = first; k <= last; k++) {
            double count = h->count[k], v = (k - HISTOGRAM_HALF) / 256.;
            Below *to = &below[k - first + 1];
            *to = to[-1];
            to->number += count, to->sum += count * v, to->square += count * v * v;
        }
        for (int i = 1, k = 0; i < POINTS - 1; i++) {
            double share = i <= POINTS / 2 ? SHARE[i - 1] : 1 - SHARE[POINTS - 2 - i];
            double place = share * (below[last - first + 1].number - 1);
            while (below[k + 1].number <= place)
                k++;
            int next = k;
            while (next < last - first && below[next + 1].number <= place + 1)
                next++;
            point[i] = first - HISTOGRAM_HALF + (int)rint(k + (place - floor(place)) * (next - k));
        }
        point[0] = point_code(h->low), point[POINTS - 1] = point_code(h->high);
        for (int i = 1; i < POINTS; i++)
            if (point[i] < point[i - 1])
                point[i] = point[i - 1];
        block_curve(b, band);
    }
    free(all);
    return bad ? -1 : 0;
}

static Below below_at(const NblEncoder *e, int band, double v)
{
    double at = v * 256 + .5 - e->first_bin[band];
    int bins = e->bins[band];
    const Below *b = e->below[band];
    if (!(at > 0))
        return b[0];
    if (at >= bins)
        return b[bins];
    int k = (int)at;
    double part = at - k;
    return (Below){b[k].number + part * (b[k + 1].number - b[k].number), b[k].sum + part * (b[k + 1].sum - b[k].sum),
                   b[k].square + part * (b[k + 1].square - b[k].square)};
}

static double band_bits(NblEncoder *e, int band, double *share)
{
    Block *b = &e->b;
    Table *t = &b->table[band];
    double step = band_step(b, band), bits = 0, total = e->below[band][e->bins[band]].number;
    double n = 0, x = 0, xx = 0, v = 0, vv = 0, xv = 0;
    table_frequencies(t, &b->curve[band], step);
    if (share)
        table_values(t, &b->curve[band], step, b->flags);
    for (int j = 0; j < OFFSETS; j++) {
        double inside = 0;
        Below low = below_at(e, band, (t->first - offset(j) - .5) * step);
        for (int s = 0; s < t->known; s++) {
            Below high = below_at(e, band, (t->first + s - offset(j) + .5) * step);
            double count = high.number - low.number, sum = high.sum - low.sum;
            if (count > 0)
                bits += count * (FREQ_BITS - log2(t->symbol[j][s].size));
            inside += count;
            if (share) {
                double value = t->symbol[j][s].value;
                n += count, x += sum, xx += high.square - low.square;
                v += count * value, vv += count * value * value, xv += sum * value;
            }
            low = high;
        }
        bits += (total - inside) * (FREQ_BITS - log2(t->symbol[j][t->known].size) + 32);
    }
    if (share) {
        double var_x = n * xx - x * x, var_v = n * vv - v * v, both = n * xv - x * v;
        *share = !(var_x > 1e-9 * n * n) ? 1 : !(var_v > 1e-9 * n * n) ? 0 : fmin(both * both / (var_x * var_v), 1);
    }
    return bits / OFFSETS;
}

static void set_scale(Block *b, double scale)
{
    for (int i = 0; i < BANDS - 1; i++)
        b->step[i] = (float)(BAND_STEP[i] * scale);
}

static double groups_size(NblEncoder *e, double scale)
{
    Block *b = &e->b;
    int groups = (b->frames + G - 1) / G, states = b->pixels < STATES_FROM ? 1 : STATES;
    double bits = 0;
    set_scale(b, scale);
    for (int band = 0; band < BANDS; band++)
        if (e->below[band])
            bits += band_bits(e, band, NULL);
    double packet = 4 + (states == 1 ? EXTRA_BYTES_ONE_STATE : EXTRA_BYTES_MANY_STATES);
    return bits / 8 + groups * (packet + number_size((size_t)(packet + bits / 8 / groups)));
}

static uint16_t *symbol_row(const NblEncoder *e, int y)
{
    return e->symbol + (size_t)y * e->b.columns * PATCH * G;
}

static int32_t *round_strip(NblEncoder *e, int group, int y0, int32_t *escaped)
{
    const Block *b = &e->b;
    int rows = strip_rows(b, y0), n = load_bands(e, group, y0, rows);
    int32_t first[PATCH * G], known[PATCH * G];
    float inverse[PATCH * G];
    for (int i = 0; i < PATCH * G; i++) {
        int band = BAND_OF[n < G][i % G];
        first[i] = b->table[band].first, known[i] = b->table[band].known;
        inverse[i] = (float)(1 / band_step(b, band));
    }
    for (int y = 0; y < rows; y++) {
        size_t from = (size_t)(y0 + y) * b->width;
        offsets(group_seed(b, group), from * G, (size_t)b->width * G, e->offset);
        for (int k = 0; k < b->columns; k++) {
            const float *restrict p = plane_row(b, y) + k * PATCH * G;
            const uint8_t *restrict offset = e->offset + k * PATCH * G;
            uint16_t *restrict code = symbol_row(e, y0 + y) + k * PATCH * G;
            int32_t number[PATCH * G], outside = 0;
            for (int i = 0; i < PATCH * G; i++) {
                float v = p[i] * inverse[i] + (offset[i] + .5f) / OFFSETS;
                v = v > -NUMBER_MAX ? v : -NUMBER_MAX;
                v = v < NUMBER_MAX ? v : NUMBER_MAX;
                number[i] = (int32_t)v;
                number[i] -= number[i] > v;
            }
            for (int i = 0; i < PATCH * G; i++) {
                int32_t at = number[i] - first[i], in = -((at >= 0) & (at < known[i]));
                outside |= ~in;
                code[i] = offset[i] << 8 | (at & in) | (KNOWN & ~in);
            }
            for (int i = 0; outside && i < PATCH * G; i++)
                if ((code[i] & 255) == KNOWN && i % G < n && k * PATCH + i / G < b->width && !b->still[from + k * PATCH + i / G])
                    *escaped++ = number[i];
        }
    }
    return escaped;
}

static inline void put_value(const Table *t, int code, uint64_t *state, uint8_t **out, int32_t **escaped)
{
    int k = code & 255;
    if (k == KNOWN) {
        uint32_t number = *--*escaped;
        k = t->known;
        rans_put(state, out, number >> 16, 1, 16);
        rans_put(state, out, number & 65535, 1, 16);
    }
    const Symbol *symbol = &t->symbol[code >> 8][k];
    rans_put(state, out, symbol->start, symbol->size, FREQ_BITS);
}

static void put_group(NblEncoder *e, int group)
{
    const Block *b = &e->b;
    int at[G], n = group_frames(b, group, at), states = b->pixels < STATES_FROM ? 1 : STATES;
    uint8_t *end = e->code + (size_t)b->pixels * G * CODE_BYTES_MAX, *out = end;
    uint64_t state[STATES];
    int32_t *escaped = e->escaped;
    const Table *table[G];
    for (int y0 = 0; y0 < b->height; y0 += PATCH)
        escaped = round_strip(e, group, y0, escaped);
    for (int c = 0; c < G; c++)
        table[c] = &b->table[BAND_OF[n < G][c]];
    for (int k = 0; k < STATES; k++)
        state[k] = first_state(states);
    for (int i = b->pixels - 1; i >= 0; i--) {
        const uint16_t *code = symbol_row(e, i / b->width) + i % b->width * G;
        if (b->still[i])
            continue;
        if (n == G && states == STATES)
            for (int c = G - STATES; c >= 0; c -= STATES) {
                put_value(table[c + 3], code[c + 3], &state[3], &out, &escaped);
                put_value(table[c + 2], code[c + 2], &state[2], &out, &escaped);
                put_value(table[c + 1], code[c + 1], &state[1], &out, &escaped);
                put_value(table[c], code[c], &state[0], &out, &escaped);
            }
        else
            for (int c = n - 1; c >= 0; c--)
                put_value(table[c], code[c], &state[c % states], &out, &escaped);
    }
    put_bytes(&e->out, &(uint8_t){0}, 1);
    if (states == 1)
        for (int k = 0; k < STATE_BYTES_MIN || state[0]; k++, state[0] >>= 8)
            put_bytes(&e->out, &(uint8_t){state[0] & 255}, 1);
    else
        for (int k = 0; k < STATES; k++) {
            put32(&e->out, (uint32_t)state[k]);
            put32(&e->out, state[k] >> 32);
        }
    put_bytes(&e->out, out, end - out);
}

static int put_packets(NblEncoder *e, const Buffer *model, double most)
{
    Block *b = &e->b;
    int groups = (b->frames + G - 1) / G;
    double low = SCALE_MIN, high = SCALE_MAX;
    size_t *end = realloc(e->packet_end, (groups + 1) * sizeof *end);
    if (!end)
        return -1;
    e->packet_end = end;
    set_scale(b, 1);
    e->out.size = 0;
    put_block(&e->out, b, model);
    double chance = sqrt((double)b->pixels * b->frames) / 4;
    uint8_t header[NBL_HEADER_SIZE];
    nbl_write_header(header, b->height, b->width, b->sign_flip);
    size_t block_size = e->out.size + 4;
    double left = most - NBL_HEADER_SIZE - block_size - number_size(block_size) - chance;
    if (groups_size(e, high) > left)
        return 0;
    for (int i = 0; i < 24 && high > low * 1.00005; i++) {
        double middle = sqrt(low * high);
        if (groups_size(e, middle) > left)
            low = middle;
        else
            high = middle;
    }
    for (; high <= SCALE_MAX * SCALE_GROWTH; high *= SCALE_GROWTH) {
        double size = NBL_HEADER_SIZE;
        set_scale(b, high);
        for (int band = 0; band < BANDS; band++) {
            double share = 1;
            if (e->below[band])
                band_bits(e, band, &share);
            b->share[band] = (uint16_t)rint(share * 65535);
        }
        e->out.size = 0;
        put_block(&e->out, b, model);
        for (int i = 0; i <= groups; i++) {
            if (i)
                put_group(e, i - 1);
            if (e->out.failed)
                return -1;
            size_t start = i ? end[i - 1] : 0;
            uint8_t *packet = e->out.data + start;
            packet[0] |= NBL_CRC;
            put32(&e->out, packet_crc(header, packet, e->out.size - start));
            end[i] = e->out.size;
            size += (double)(end[i] - start) + number_size(end[i] - start);
        }
        if (e->out.failed)
            return -1;
        if (size <= most)
            return groups + 1;
    }
    return 0;
}

int nbl_block_frames(int height, int width, int frames_left)
{
    int64_t pixels = (int64_t)height * width;
    int most = (int)(BLOCK_BYTES / 2 / (pixels > PATCH_PIXELS ? pixels : PATCH_PIXELS) / G * G);
    if (most < BLOCK_FRAMES_MIN)
        most = BLOCK_FRAMES_MIN;
    return frames_left > most + most / 2 ? most : frames_left;
}

int nbl_encode_from(NblEncoder *e, NblRead read, void *source, int count, double target)
{
    Block *b = &e->b;
    double most = 2. * b->pixels * count / target;
    if (count < FRAMES_MIN || count > FRAMES_MAX || !(target > 0))
        return 0;
    b->frames = count;
    e->read = read, e->source = source, e->unread = 0;
    e->out.failed = 0;
    forget_components(e);
    if (measure_pixels(e) || fit_filter(e, 0) || find_components(e))
        return -1;
    Buffer model = {0};
    size_t model_most = (size_t)fmax(fmin(most / MODEL_PART, MODEL_BYTES_MAX), 1);
    int bad = round_model(e, 1, model_most, &model);
    while (bad > 0)
        bad = round_model(e, b->unit * UNIT_GROWTH, model_most, &model);
    forget_components(e);
    if (!bad) {
        block_model(b);
        bad = fit_filter(e, 1) || measure_bands(e);
    }
    int packets = bad ? -1 : put_packets(e, &model, most);
    free(model.data);
    if (e->unread)
        return -1;
    return packets;
}

typedef struct {
    const uint16_t *frames;
    size_t height, width;
} Array;

static int read_array(void *source, int frame, int y, int rows, uint16_t *to)
{
    const Array *a = source;
    memcpy(to, a->frames + (frame * a->height + y) * a->width, rows * a->width * sizeof *to);
    return 0;
}

int nbl_encode(NblEncoder *e, const uint16_t *frames, int count, double target)
{
    return nbl_encode_from(e, read_array, &(Array){frames, e->b.height, e->b.width}, count, target);
}

const uint8_t *nbl_packet(const NblEncoder *e, int i, size_t *size)
{
    size_t from = i ? e->packet_end[i - 1] : 0;
    *size = e->packet_end[i] - from;
    return e->out.data + from;
}

NblEncoder *nbl_encoder_new(int height, int width, int is_signed)
{
    NblEncoder *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    if (!block_new(&e->b, height, width, is_signed)) {
        size_t n = (size_t)height * width;
        e->inverse_sd = malloc(n * sizeof *e->inverse_sd);
        e->rows = calloc((size_t)2 * G * (strip_rows(&e->b, 0) + ORDER) * width, sizeof *e->rows);
        size_t row = (size_t)e->b.columns * PATCH * G;
        e->offset = calloc(row, 1);
        e->symbol = malloc(height * row * sizeof *e->symbol);
        e->escaped = malloc(n * G * sizeof *e->escaped);
        e->code = malloc(n * G * CODE_BYTES_MAX);
        if (e->inverse_sd && e->rows && e->offset && e->symbol && e->escaped && e->code)
            return e;
    }
    nbl_encoder_free(e);
    return NULL;
}

void nbl_encoder_free(NblEncoder *e)
{
    if (!e)
        return;
    forget_components(e);
    block_free(&e->b);
    for (int band = 0; band < BANDS; band++)
        free(e->below[band]);
    free(e->inverse_sd), free(e->rows), free(e->offset), free(e->symbol), free(e->escaped), free(e->code);
    free(e->component), free(e->out.data), free(e->packet_end);
    free(e);
}
