/* SPDX-License-Identifier: Apache-2.0 */
#include "nbc.h"
#include "rans.h"
#include "crc.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PIXELS (1 << 24)

#define WINDOW 8
#define TAPS 10
#define WEIGHT_BITS 12

#define BINS 64
#define RESIDUAL_MAX 1023
#define ESCAPE (2 * RESIDUAL_MAX + 1)
#define SYMBOLS (2 * RESIDUAL_MAX + 2)
#define ESCAPE_LOW_BITS 10
#define ESCAPE_HIGH_BITS 7
#define COUNT_STEP 16
#define REBUILD_PART 32
#ifndef HALVE_ABOVE
#define HALVE_ABOVE (1u << 31)
#endif

#define LOOK_BITS 10

#define RICE_ESCAPE 16
#define RICE_MEMORY 64

#define FIT_FIRST 8
#define FIT_COUNT 101

typedef struct {
    int height, width, pixels, sign_flip;
    int frames;
    int weighted;
    int16_t weights[TAPS];
    uint16_t *window;
    uint16_t *now;
    const uint16_t *back1, *back2;
    int32_t *sum;
    int32_t *mean;
    int32_t *change;
    uint8_t bin[65536];
    uint32_t histogram[65536];
    uint32_t count[BINS][SYMBOLS];
    uint32_t start[BINS][SYMBOLS + 1];
    uint16_t look[BINS][1 << LOOK_BITS];
    uint64_t total[BINS], built[BINS];
} Model;

struct NbcEncoder {
    Model m;
    int32_t *residual;
    int fitted, judged, helps, pending;
    int16_t weights[TAPS];
    double normal[TAPS][TAPS + 1];
    uint32_t trial[2][BINS][SYMBOLS];
};

struct NbcDecoder {
    Model m;
    uint8_t header[NBC_HEADER_SIZE];
    int last_error;
};

static int size_ok(int64_t height, int64_t width)
{
    return height > 0 && width > 0 && height <= MAX_PIXELS && width <= MAX_PIXELS && height * width <= MAX_PIXELS;
}

void nbc_write_header(uint8_t header[NBC_HEADER_SIZE], int height, int width, int is_signed)
{
    memcpy(header, "NBC3", 4);
    write32(header + 4, STREAM_CRC | !!is_signed);
    write32(header + 8, height);
    write32(header + 12, width);
}

int nbc_read_header(const uint8_t header[NBC_HEADER_SIZE], int *height, int *width, int *is_signed)
{
    uint32_t s = read32(header + 4), h = read32(header + 8), w = read32(header + 12);
    if (memcmp(header, "NBC3", 4) || s & ~(STREAM_CRC | 1) || !size_ok(h, w))
        return -1;
    *height = h, *width = w, *is_signed = s & 1;
    return 0;
}

size_t nbc_packet_bound(int height, int width)
{
    return 5 * (size_t)height * width + 64 + 4;
}

static int model_alloc(Model *m, int height, int width, int is_signed)
{
    if (!size_ok(height, width))
        return -1;
    size_t n = (size_t)height * width;
    m->height = height, m->width = width, m->pixels = n;
    m->sign_flip = is_signed ? 0x8000 : 0;
    m->window = malloc(WINDOW * n * sizeof *m->window);
    m->sum = malloc(n * sizeof *m->sum);
    m->mean = malloc(n * sizeof *m->mean);
    m->change = malloc(n * sizeof *m->change);
    return m->window && m->sum && m->mean && m->change ? 0 : -1;
}

static void model_free(Model *m)
{
    free(m->window);
    free(m->sum);
    free(m->mean);
    free(m->change);
}

static void key_begin(Model *m)
{
    m->now = m->window;
    m->frames = 0;
}

static void build_tables(Model *m)
{
    for (int b = 0; b < BINS; b++) {
        uint32_t *count = m->count[b], *start = m->start[b];
        if (m->total[b] > HALVE_ABOVE) {
            m->total[b] = 0;
            for (int s = 0; s < SYMBOLS; s++)
                m->total[b] += count[s] = (count[s] + 1) / 2;
            m->built[b] = 0;
        }
        uint64_t total = m->total[b];
        if ((total - m->built[b]) * REBUILD_PART < total)
            continue;
        m->built[b] = total;
        int best = 0;
        uint32_t last = 0, freq = 1;
        start[0] = 0;
        for (int s = 0; s < SYMBOLS; s++) {
            if (count[s] > count[best])
                best = s;
            if (count[s] != last) {
                last = count[s];
                freq = 1 + (uint32_t)((uint64_t)last * ((1 << FREQ_BITS) - SYMBOLS) / total);
            }
            start[s + 1] = start[s] + freq;
        }
        uint32_t rest = (1 << FREQ_BITS) - start[SYMBOLS];
        for (int s = best + 1; s <= SYMBOLS; s++)
            start[s] += rest;
        for (int j = 0, s = 0; j < 1 << LOOK_BITS; j++) {
            while (start[s + 1] <= (uint32_t)j << (FREQ_BITS - LOOK_BITS))
                s++;
            m->look[b][j] = s;
        }
    }
}

static void frame_end(Model *m)
{
    if (++m->frames == 2 * WINDOW)
        m->frames = WINDOW;
}

static inline int window_mean(const Model *m, int i)
{
    if (m->frames >= WINDOW)
        return (m->sum[i] + WINDOW / 2) / WINDOW;
    return (m->sum[i] + m->frames / 2) / m->frames;
}

static inline void set_pixel(Model *m, int i, int mean, int v)
{
    m->mean[i] = mean;
    m->change[i] = v - mean;
    m->sum[i] += v - m->now[i];
    m->now[i] = v;
}

static inline void neighbours(const Model *m, int i, int y, int x, int mean, int32_t f[TAPS])
{
    const int32_t *change = m->change + i;
    int w = m->width;
    f[0] = x >= 1 ? change[-1] : 0;
    f[1] = x >= 2 ? change[-2] : 0;
    f[2] = y >= 1 ? change[-w] : 0;
    f[3] = y >= 2 ? change[-2 * w] : 0;
    f[4] = y >= 1 && x >= 1 ? change[-w - 1] : 0;
    f[5] = y >= 1 && x + 1 < w ? change[-w + 1] : 0;
    f[6] = m->back1[i] - mean;
    f[7] = m->frames >= 2 ? m->back2[i] - mean : 0;
    f[8] = y >= 1 ? m->back1[i - w] - m->mean[i - w] : 0;
    f[9] = x >= 1 ? m->back1[i - 1] - m->mean[i - 1] : 0;
}

static inline int blend(const int16_t weights[TAPS], const int32_t f[TAPS], int mean)
{
    int64_t s = 1 << (WEIGHT_BITS - 1);
    for (int k = 0; k < TAPS; k++)
        s += (int64_t)weights[k] * f[k];
    int64_t p = mean + (s >> WEIGHT_BITS);
    return p < 0 ? 0 : p > 65535 ? 65535 : (int)p;
}

static inline int predict(const Model *m, int i, int y, int x, int mean)
{
    if (!m->weighted)
        return mean;
    int32_t f[TAPS];
    neighbours(m, i, y, x, mean, f);
    return blend(m->weights, f, mean);
}

static inline int symbol_of(int r)
{
    return r >= -RESIDUAL_MAX && r <= RESIDUAL_MAX ? r + RESIDUAL_MAX : ESCAPE;
}

static inline void count_symbol(Model *m, int b, int s)
{
    m->count[b][s] += COUNT_STEP;
    m->total[b] += COUNT_STEP;
}

static int median_edge(const uint16_t *p, int y, int x, int w)
{
    if (!y)
        return x ? p[-1] : 0;
    if (!x)
        return p[-w];
    int left = p[-1], up = p[-w], corner = p[-w - 1];
    int low = left < up ? left : up, high = left < up ? up : left;
    return corner >= high ? low : corner <= low ? high : left + up - corner;
}

static void start_from_key(Model *m)
{
    uint32_t *h = m->histogram;
    memset(m->window + m->pixels, 0, (WINDOW - 1) * (size_t)m->pixels * sizeof *m->window);
    memset(h, 0, sizeof m->histogram);
    for (int i = 0; i < m->pixels; i++) {
        m->sum[i] = m->now[i];
        h[m->now[i]]++;
    }
    int64_t below = 0;
    for (int k = 1, value = 0, v = 0; k <= BINS; k++) {
        int edge = 65536;
        if (k < BINS) {
            int64_t place = (int64_t)k * (m->pixels - 1), rank = place / BINS;
            while (below + h[v] <= rank)
                below += h[v++];
            int next = v;
            if (below + h[v] == rank + 1 && rank + 1 < m->pixels)
                for (next++; !h[next];)
                    next++;
            edge = v + ((next - v) * (int)(place % BINS) + BINS - 1) / BINS;
        }
        while (value < edge)
            m->bin[value++] = k - 1;
    }
    for (int b = 0; b < BINS; b++) {
        for (int s = 0; s < SYMBOLS; s++)
            m->count[b][s] = 1;
        m->total[b] = SYMBOLS;
        m->built[b] = 0;
    }
    for (int y = 0, i = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++, i++) {
            int p = median_edge(m->now + i, y, x, m->width);
            count_symbol(m, m->bin[p], symbol_of(m->now[i] - p));
        }
}

static void frame_begin(Model *m)
{
    size_t n = m->pixels;
    if (m->frames == 1)
        start_from_key(m);
    m->now = m->window + m->frames % WINDOW * n;
    m->back1 = m->window + (m->frames + WINDOW - 1) % WINDOW * n;
    m->back2 = m->window + (m->frames + WINDOW - 2) % WINDOW * n;
    build_tables(m);
}

typedef struct {
    uint32_t sum, count;
} Rice;

static int rice_parameter(const Rice *c)
{
    int k = 0;
    while (c->count << k < c->sum)
        k++;
    return k;
}

static void rice_update(Rice *c, int r)
{
    c->sum += abs(r);
    if (++c->count == RICE_MEMORY)
        c->sum /= 2, c->count /= 2;
}

static uint8_t *encode_key(Model *m, const uint16_t *frame, uint8_t *out)
{
    Rice c = {RICE_MEMORY, 1};
    uint64_t bits = 0;
    int held = 0;
    key_begin(m);
    for (int y = 0, i = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++, i++) {
            m->now[i] = frame[i] ^ m->sign_flip;
            int r = (m->now[i] - median_edge(m->now + i, y, x, m->width)) & 65535;
            if (r > 32767)
                r -= 65536;
            uint32_t u = r < 0 ? -2 * r - 1 : 2 * r;
            int k = rice_parameter(&c), q = u >> k;
            if (q < RICE_ESCAPE) {
                bits |= (uint64_t)((u & ((1u << k) - 1)) << 1 | 1) << (held + q);
                held += q + 1 + k;
            } else {
                bits |= (uint64_t)u << (held + RICE_ESCAPE);
                held += RICE_ESCAPE + 16;
            }
            for (; held >= 8; held -= 8, bits >>= 8)
                *out++ = bits;
            rice_update(&c, r);
        }
    if (held)
        *out++ = bits;
    m->frames = 1;
    return out;
}

static int decode_key(Model *m, const uint8_t *in, size_t size, uint16_t *frame)
{
    Rice c = {RICE_MEMORY, 1};
    uint64_t bits = 0;
    int held = 0;
    size_t at = 0;
    key_begin(m);
    for (int y = 0, i = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++, i++) {
            for (; held < 32 && at < size; held += 8)
                bits |= (uint64_t)in[at++] << held;
            int k = rice_parameter(&c), q = 0, used;
            uint32_t u;
            while (q < RICE_ESCAPE && !(bits >> q & 1))
                q++;
            if (q < RICE_ESCAPE) {
                u = (uint32_t)q << k | (bits >> (q + 1) & ((1u << k) - 1));
                used = q + 1 + k;
            } else {
                u = bits >> RICE_ESCAPE & 65535;
                used = RICE_ESCAPE + 16;
            }
            if (used > held || u > 65535)
                return -1;
            bits >>= used;
            held -= used;
            int r = u & 1 ? -(int)(u / 2) - 1 : (int)(u / 2);
            m->now[i] = median_edge(m->now + i, y, x, m->width) + r;
            frame[i] = m->now[i] ^ m->sign_flip;
            rice_update(&c, r);
        }
    if (at < size || held >= 8 || bits)
        return -1;
    m->frames = 1;
    return 0;
}

static void solve(double normal[TAPS][TAPS + 1], int16_t weights[TAPS])
{
    double a[TAPS][TAPS + 1];
    int usable[TAPS];
    memcpy(a, normal, sizeof a);
    for (int c = 0; c < TAPS; c++) {
        usable[c] = a[c][c] > 1e-9 * normal[c][c];
        for (int j = 0; j < TAPS && usable[c]; j++) {
            double q = a[j][c] / a[c][c];
            for (int k = c; k <= TAPS && j != c; k++)
                a[j][k] -= q * a[c][k];
        }
    }
    for (int k = 0; k < TAPS; k++)
        weights[k] = usable[k] ? lround(fmax(-32767, fmin(32767, a[k][TAPS] / a[k][k] * (1 << WEIGHT_BITS)))) : 0;
}

static double cost_in_bits(uint32_t trial[BINS][SYMBOLS])
{
    double bits = 0;
    for (int b = 0; b < BINS; b++) {
        double total = 0;
        for (int s = 0; s < SYMBOLS; s++) {
            double n = trial[b][s];
            total += n;
            if (n > 0)
                bits -= n * log2(n);
        }
        if (total > 0)
            bits += total * log2(total);
        bits += (ESCAPE_LOW_BITS + ESCAPE_HIGH_BITS) * (double)trial[b][ESCAPE];
    }
    return bits;
}

static void fit_pixel(NbcEncoder *e, int i, int y, int x, int mean, int v)
{
    int32_t f[TAPS];
    int b = e->m.bin[mean];
    neighbours(&e->m, i, y, x, mean, f);
    e->trial[0][b][symbol_of(v - mean)]++;
    e->trial[1][b][symbol_of(v - blend(e->weights, f, mean))]++;
    double g[TAPS + 1];
    for (int j = 0; j < TAPS; j++)
        g[j] = f[j];
    g[TAPS] = v - mean;
    for (int j = 0; j < TAPS; j++)
        for (int k = 0; k <= TAPS; k++)
            e->normal[j][k] += g[j] * g[k];
}

static void judge_weights(NbcEncoder *e)
{
    if (e->judged == e->fitted)
        return;
    e->judged = e->fitted;
    e->helps = cost_in_bits(e->trial[1]) < cost_in_bits(e->trial[0]);
    e->pending = e->helps;
}

static uint8_t *encode_frame(NbcEncoder *e, const uint16_t *frame, uint8_t *out, uint8_t *end)
{
    Model *m = &e->m;
    int fit = e->fitted < FIT_COUNT && m->frames >= FIT_FIRST;
    frame_begin(m);
    for (int y = 0, i = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++, i++) {
            int v = frame[i] ^ m->sign_flip, mean = window_mean(m, i);
            e->residual[i] = v - predict(m, i, y, x, mean);
            if (fit)
                fit_pixel(e, i, y, x, mean, v);
            set_pixel(m, i, mean, v);
        }
    if (fit) {
        solve(e->normal, e->weights);
        e->fitted++;
    }
    frame_end(m);

    uint64_t state = RANS_FIRST;
    uint8_t *at = end;
    for (int i = m->pixels - 1; i >= 0; i--) {
        int b = m->bin[m->mean[i]], s = symbol_of(e->residual[i]);
        if (s == ESCAPE) {
            uint32_t u = e->residual[i] + 65535;
            rans_put(&state, &at, u >> ESCAPE_LOW_BITS, 1, ESCAPE_HIGH_BITS);
            rans_put(&state, &at, u & ((1 << ESCAPE_LOW_BITS) - 1), 1, ESCAPE_LOW_BITS);
        }
        rans_put(&state, &at, m->start[b][s], m->start[b][s + 1] - m->start[b][s], FREQ_BITS);
        count_symbol(m, b, s);
    }
    int state_bytes = STATE_BYTES_MIN;
    while (state_bytes < 8 && state >> 8 * state_bytes)
        state_bytes++;
    at -= state_bytes;
    for (int k = 0; k < state_bytes; k++)
        at[k] = state >> 8 * k;
    memmove(out, at, end - at);
    return out + (end - at);
}

static size_t encode_packet(NbcEncoder *e, const uint16_t *frame, int key, uint8_t *packet)
{
    Model *m = &e->m;
    uint8_t *out = packet + 1;
    key = key || !m->frames;
    if (key || e->fitted == FIT_COUNT)
        judge_weights(e);
    if (key) {
        *packet = NBC_KEY;
        m->weighted = 0;
        e->pending = e->helps;
        return encode_key(m, frame, out) - packet;
    }
    *packet = 0;
    if (e->pending) {
        *packet = NBC_WEIGHTS;
        e->pending = 0;
        m->weighted = 1;
        memcpy(m->weights, e->weights, sizeof m->weights);
        for (int k = 0; k < TAPS; k++) {
            *out++ = m->weights[k] & 255;
            *out++ = m->weights[k] >> 8 & 255;
        }
    }
    return encode_frame(e, frame, out, packet + nbc_packet_bound(m->height, m->width) - 4) - packet;
}

size_t nbc_encode(NbcEncoder *e, const uint16_t *frame, int key, uint8_t *packet)
{
    uint8_t header[NBC_HEADER_SIZE];
    size_t size = encode_packet(e, frame, key, packet);
    nbc_write_header(header, e->m.height, e->m.width, e->m.sign_flip);
    packet[0] |= NBC_CRC;
    write32(packet + size, packet_crc(header, packet, size));
    return size + 4;
}

static int decode_frame(Model *m, const uint8_t *in, size_t size, uint16_t *frame)
{
    if (size < STATE_BYTES_MIN)
        return -1;
    const uint8_t *end = in + size;
    int state_bytes = STATE_BYTES_MIN + (size - STATE_BYTES_MIN) % 4;
    uint64_t state = 0;
    for (int k = 0; k < state_bytes; k++)
        state |= (uint64_t)*in++ << 8 * k;
    frame_begin(m);
    for (int y = 0, i = 0; y < m->height; y++)
        for (int x = 0; x < m->width; x++, i++) {
            int mean = window_mean(m, i), b = m->bin[mean];
            const uint32_t *start = m->start[b];
            uint32_t slot = state & ((1 << FREQ_BITS) - 1);
            int s = m->look[b][slot >> (FREQ_BITS - LOOK_BITS)];
            while (start[s + 1] <= slot)
                s++;
            state = (start[s + 1] - start[s]) * (state >> FREQ_BITS) + slot - start[s];
            rans_refill(&state, &in, end);
            int r = s - RESIDUAL_MAX;
            if (s == ESCAPE) {
                int low = state & ((1 << ESCAPE_LOW_BITS) - 1);
                state >>= ESCAPE_LOW_BITS;
                rans_refill(&state, &in, end);
                int high = state & ((1 << ESCAPE_HIGH_BITS) - 1);
                state >>= ESCAPE_HIGH_BITS;
                rans_refill(&state, &in, end);
                r = (high << ESCAPE_LOW_BITS | low) - 65535;
            }
            int v = predict(m, i, y, x, mean) + r;
            if (v < 0 || v > 65535)
                return -1;
            frame[i] = v ^ m->sign_flip;
            set_pixel(m, i, mean, v);
            count_symbol(m, b, s);
        }
    if (in != end || state != RANS_FIRST)
        return -1;
    frame_end(m);
    return 0;
}

static int decode_packet(Model *m, const uint8_t *in, size_t size, uint16_t *frame)
{
    if (!size)
        return -1;
    int flags = *in++ & ~NBC_CRC;
    if (flags > (NBC_KEY | NBC_WEIGHTS))
        return -1;
    size--;
    if (flags & NBC_KEY)
        m->weighted = 0;
    else if (!m->frames)
        return -1;
    if (flags & NBC_WEIGHTS) {
        if (size < 2 * TAPS)
            return -1;
        for (int k = 0; k < TAPS; k++, in += 2)
            m->weights[k] = (int16_t)(in[0] | in[1] << 8);
        size -= 2 * TAPS;
        m->weighted = 1;
    }
    return flags & NBC_KEY ? decode_key(m, in, size, frame) : decode_frame(m, in, size, frame);
}

int nbc_decode(NbcDecoder *d, const uint8_t *packet, size_t size, uint16_t *frame)
{
    if (check_crc(d->header, packet, &size, NBC_CRC))
        d->last_error = NBC_BAD_CRC;
    else if (decode_packet(&d->m, packet, size, frame))
        d->last_error = NBC_ERROR;
    else {
        d->last_error = NBC_OK;
        return 0;
    }
    d->m.frames = 0;
    return -1;
}

NbcEncoder *nbc_encoder_new(int height, int width, int is_signed)
{
    NbcEncoder *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    if (model_alloc(&e->m, height, width, is_signed) ||
        !(e->residual = malloc(e->m.pixels * sizeof *e->residual))) {
        nbc_encoder_free(e);
        return NULL;
    }
    return e;
}

void nbc_encoder_free(NbcEncoder *e)
{
    if (!e)
        return;
    model_free(&e->m);
    free(e->residual);
    free(e);
}

NbcDecoder *nbc_decoder_new(int height, int width, int is_signed)
{
    uint8_t header[NBC_HEADER_SIZE];
    nbc_write_header(header, height, width, is_signed);
    return nbc_decoder_from_header(header);
}

int nbc_decoder_last_error(const NbcDecoder *d)
{
    return d->last_error;
}

NbcDecoder *nbc_decoder_from_header(const uint8_t header[NBC_HEADER_SIZE])
{
    int height, width, is_signed;
    if (nbc_read_header(header, &height, &width, &is_signed))
        return NULL;
    NbcDecoder *d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    if (model_alloc(&d->m, height, width, is_signed)) {
        nbc_decoder_free(d);
        return NULL;
    }
    memcpy(d->header, header, sizeof d->header);
    return d;
}

void nbc_decoder_free(NbcDecoder *d)
{
    if (!d)
        return;
    model_free(&d->m);
    free(d);
}
