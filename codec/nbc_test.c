/* SPDX-License-Identifier: Apache-2.0 */
#include "nbc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(ok) ((ok) ? (void)0 : fail(#ok, __LINE__))
#define FIT_FRAMES 109
#define DAMAGED_STREAMS 1000
#define DAMAGED_KEYS 12

enum { SHARED_NOISE, JUMPS, UNIFORM, FLAT, FEW_VALUES, RUNS };

typedef struct {
    int kind, frames, height, width;
} Shape;

typedef struct {
    uint8_t *data;
    size_t size;
} Packet;

static uint32_t seed = 1;

static void fail(const char *what, int line)
{
    fprintf(stderr, "nbc_test: line %d: %s\n", line, what);
    exit(1);
}

static uint32_t draw(uint32_t below)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed % below;
}

static int noise(int size)
{
    return (int)(draw(size) + draw(size) + draw(size) + draw(size)) - 2 * size;
}

static uint16_t *make_movie(Shape s)
{
    size_t n = (size_t)s.frames * s.height * s.width;
    uint16_t *movie = malloc(n * sizeof *movie);
    CHECK(movie);
    int last = 0;
    for (size_t i = 0; i < n; i++) {
        int x = i % s.width, y = i / s.width % s.height, t = i / s.width / s.height;
        last = noise(50) + (x ? last * 4 / 5 : 0);
        movie[i] = s.kind == SHARED_NOISE ? 5000 + 40 * y + last
                 : s.kind == UNIFORM      ? (int)draw(65536)
                 : s.kind == FLAT         ? 7
                 : s.kind == FEW_VALUES   ? 13 + noise(2)
                 : s.kind == RUNS         ? draw(5) ? 1 : 120 + (int)draw(9)
                 : t % 3 == 0 && y % 2 == 0 ? 65535
                 : t % 3 == 1 && y % 2 == 1 ? 0
                                            : 1000 + noise(10);
    }
    return movie;
}

static Packet *encode(const uint16_t *movie, Shape s, int is_signed, int fit_first, int key_every)
{
    size_t n = (size_t)s.height * s.width, bound = nbc_packet_bound(s.height, s.width);
    NbcEncoder *e = nbc_encoder_new(s.height, s.width, is_signed);
    Packet *packets = calloc(s.frames, sizeof *packets);
    uint8_t *buffer = malloc(bound);
    CHECK(e && packets && buffer);
    for (int t = 0; fit_first && t < s.frames && t < FIT_FRAMES; t++)
        nbc_encode(e, movie + t * n, 0, buffer);
    for (int t = 0; t < s.frames; t++) {
        size_t size = nbc_encode(e, movie + t * n, t % key_every == 0, buffer);
        CHECK(size <= bound);
        packets[t].size = size;
        packets[t].data = malloc(size);
        CHECK(packets[t].data);
        memcpy(packets[t].data, buffer, size);
    }
    nbc_encoder_free(e);
    free(buffer);
    return packets;
}

static void free_packets(Packet *packets, int frames)
{
    for (int t = 0; t < frames; t++)
        free(packets[t].data);
    free(packets);
}

static void check_decode(const Packet *packets, const uint16_t *movie, Shape s, int is_signed, int legacy)
{
    size_t n = (size_t)s.height * s.width;
    uint8_t header[NBC_HEADER_SIZE];
    nbc_write_header(header, s.height, s.width, is_signed);
    if (legacy)
        header[4] = is_signed;
    NbcDecoder *d = nbc_decoder_from_header(header);
    uint16_t *frame = malloc(n * sizeof *frame);
    CHECK(d && frame);
    for (int t = 0; t < s.frames; t++) {
        CHECK(!nbc_decode(d, packets[t].data, packets[t].size, frame));
        CHECK(!memcmp(frame, movie + t * n, n * sizeof *frame));
    }
    nbc_decoder_free(d);
    free(frame);
}

static void test_round_trips(void)
{
    static const Shape shapes[] = {
        {SHARED_NOISE, 150, 20, 33}, {SHARED_NOISE, 150, 1, 600}, {JUMPS, 40, 16, 24}, {UNIFORM, 12, 1, 7},
        {UNIFORM, 12, 9, 1},         {UNIFORM, 1, 3, 1},          {FLAT, 120, 4, 5},
        {SHARED_NOISE, 1, 14, 180},  {FEW_VALUES, 180, 1, 89},    {FEW_VALUES, 60, 32, 16},
        {FEW_VALUES, 14, 32, 32},    {FEW_VALUES, 1, 64, 33},     {FLAT, 1, 1, 1},
        {FLAT, 20, 1, 1},            {FLAT, 1, 1, 412},           {FLAT, 3, 1, 70000},
        {RUNS, 1, 1, 70000},         {SHARED_NOISE, 12, 1, 70000},
    };
    for (size_t k = 0; k < sizeof shapes / sizeof *shapes; k++) {
        Shape s = shapes[k];
        uint16_t *movie = make_movie(s);
        for (int mode = 0; mode < 6; mode++) {
            int is_signed = mode & 1, fit_first = mode < 2, key_every = mode < 4 ? s.frames : 20;
            Packet *packets = encode(movie, s, is_signed, fit_first, key_every);
            check_decode(packets, movie, s, is_signed, 0);
            int weights_at = fit_first ? 1 : FIT_FRAMES;
            if (s.kind == SHARED_NOISE && s.frames > weights_at && mode < 4)
                CHECK(packets[weights_at].data[0] == (NBC_CRC | NBC_WEIGHTS));
            if (s.kind == FEW_VALUES && s.frames > 1)
                CHECK(packets[1].size < (size_t)s.height * s.width);
            free_packets(packets, s.frames);
        }
        free(movie);
    }
}

static void test_weights_on_key_frame(void)
{
    Shape s = {SHARED_NOISE, 120, 20, 33};
    uint16_t *movie = make_movie(s);
    Packet *p = encode(movie, s, 0, 1, s.frames);
    CHECK(p[0].data[0] == (NBC_CRC | NBC_KEY) && p[1].data[0] == (NBC_CRC | NBC_WEIGHTS));
    for (int i = 0; i < s.frames; i++) {
        p[i].data[0] &= ~NBC_CRC;
        p[i].size -= 4;
    }
    uint8_t *key = malloc(p[0].size + 20);
    CHECK(key);
    key[0] = NBC_KEY | NBC_WEIGHTS;
    memcpy(key + 1, p[1].data + 1, 20);
    memcpy(key + 21, p[0].data + 1, p[0].size - 1);
    free(p[0].data);
    p[0].data = key;
    p[0].size += 20;
    p[1].size -= 20;
    memmove(p[1].data + 1, p[1].data + 21, p[1].size - 1);
    p[1].data[0] = 0;
    check_decode(p, movie, s, 0, 1);
    free_packets(p, s.frames);
    free(movie);
}

static void test_close_key_frames(void)
{
    Shape s = {SHARED_NOISE, 60, 20, 33};
    uint16_t *movie = make_movie(s);
    Packet *p = encode(movie, s, 0, 0, 10);
    CHECK(p[1].data[0] == NBC_CRC && p[41].data[0] == (NBC_CRC | NBC_WEIGHTS));
    check_decode(p, movie, s, 0, 0);
    free_packets(p, s.frames);
    free(movie);

    s.frames = 120;
    movie = make_movie(s);
    p = encode(movie, s, 0, 0, 100);
    CHECK(p[101].data[0] == (NBC_CRC | NBC_WEIGHTS) && p[117].data[0] == (NBC_CRC | NBC_WEIGHTS));
    check_decode(p, movie, s, 0, 0);
    free_packets(p, s.frames);
    free(movie);
}

static void test_header(void)
{
    uint8_t good[NBC_HEADER_SIZE], bad[NBC_HEADER_SIZE];
    int h, w, is_signed;
    nbc_write_header(good, 4096, 4096, 1);
    CHECK(good[4] == 3);
    CHECK(!nbc_read_header(good, &h, &w, &is_signed) && h == 4096 && w == 4096 && is_signed == 1);
    static const uint8_t damage[][2] = {{3, '2'}, {4, 4}, {8, 1}, {9, 0}, {15, 255}};
    for (size_t k = 0; k < sizeof damage / sizeof *damage; k++) {
        memcpy(bad, good, sizeof bad);
        bad[damage[k][0]] = damage[k][1];
        CHECK(nbc_read_header(bad, &h, &w, &is_signed));
    }
    CHECK(!nbc_encoder_new(0, 5, 0) && !nbc_decoder_new(4097, 4096, 0) && !nbc_decoder_new(-1, -1, 0));
}

static Packet damage(Packet p)
{
    size_t extra = 1 + draw(9), size = p.size;
    int how = draw(4);
    if (how == 0)
        size = draw(p.size);
    if (how == 1)
        size += extra;
    Packet bad = {malloc(size), size};
    CHECK(bad.data || !size);
    for (size_t i = 0; i < size; i++)
        bad.data[i] = i < p.size && (how < 3 || !i) ? p.data[i] : draw(256);
    if (how == 2)
        bad.data[draw(size)] ^= 1 << draw(8);
    return bad;
}

static void test_damage(void)
{
    Shape s = {SHARED_NOISE, 120, 20, 33};
    size_t n = (size_t)s.height * s.width;
    int refused_at_once = 0, refused_later = 0, wrong_accepted = 0;
    uint16_t *movie = make_movie(s), *frame = malloc(n * sizeof *frame);
    Packet *packets = encode(movie, s, 0, 1, DAMAGED_KEYS);
    CHECK(frame);
    for (int k = 0; k < DAMAGED_STREAMS; k++) {
        NbcDecoder *d = nbc_decoder_new(s.height, s.width, 0);
        CHECK(d);
        int hit = draw(DAMAGED_KEYS), refused = -1, wrong = 0;
        for (int t = 0; t <= DAMAGED_KEYS; t++) {
            Packet p = t == hit ? damage(packets[t]) : packets[t];
            int err = nbc_decode(d, p.data, p.size, frame);
            int same = !err && !memcmp(frame, movie + t * n, n * sizeof *frame);
            if (t == hit)
                free(p.data);
            if (t < hit || t == DAMAGED_KEYS)
                CHECK(same);
            else if (refused >= 0)
                CHECK(err);
            else if (err)
                refused = t;
            else
                wrong |= !same;
        }
        refused_at_once += refused == hit;
        refused_later += refused > hit;
        wrong_accepted += wrong;
        nbc_decoder_free(d);
    }
    printf("nbc_test: %d damaged streams, %d refused at the damaged frame, %d later, %d gave a wrong frame first\n",
           DAMAGED_STREAMS, refused_at_once, refused_later, wrong_accepted);
    CHECK(refused_at_once == DAMAGED_STREAMS && !wrong_accepted);
    NbcDecoder *d = nbc_decoder_new(s.height, s.width, 0);
    CHECK(d);
    packets[0].data[1] ^= 1;
    CHECK(nbc_decode(d, packets[0].data, packets[0].size, frame) == -1);
    CHECK(nbc_decoder_last_error(d) == NBC_BAD_CRC);
    CHECK(nbc_decode(d, packets[1].data, packets[1].size, frame) == -1);
    CHECK(nbc_decoder_last_error(d) == NBC_ERROR);
    packets[0].data[1] ^= 1;
    CHECK(!nbc_decode(d, packets[0].data, packets[0].size, frame));
    CHECK(nbc_decoder_last_error(d) == NBC_OK);
    packets[1].data[0] ^= NBC_CRC;
    CHECK(nbc_decode(d, packets[1].data, packets[1].size, frame) == -1);
    CHECK(nbc_decoder_last_error(d) == NBC_BAD_CRC);
    nbc_decoder_free(d);
    free_packets(packets, s.frames);
    free(movie);
    free(frame);
}

int main(void)
{
    test_header();
    test_round_trips();
    test_weights_on_key_frame();
    test_close_key_frames();
    test_damage();
    puts("nbc_test: ok");
    return 0;
}
