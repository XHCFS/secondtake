/* SPDX-License-Identifier: Apache-2.0 */
#include "nbl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(ok) ((ok) ? (void)0 : fail(#ok, __LINE__))
#define NOISE 20.
#define TARGET 20
#define DAMAGED_STREAMS 1000

typedef struct {
    int frames, height, width, is_signed;
} Shape;

typedef struct {
    uint8_t *data;
    size_t size;
} Packet;

typedef struct {
    Packet *packets;
    int count;
} Stream;

static uint64_t seed = 1;

static void fail(const char *what, int line)
{
    fprintf(stderr, "nbl_test: line %d: %s\n", line, what);
    exit(1);
}

static double draw(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return (seed >> 11) / 9007199254740992.;
}

static double gauss(void)
{
    return sqrt(-2 * log(1 - draw())) * cos(6.283185307179586 * draw());
}

static size_t samples(Shape s)
{
    return (size_t)s.frames * s.height * s.width;
}

static uint16_t *make_movie(Shape s, double cell)
{
    uint16_t *movie = malloc(samples(s) * sizeof *movie);
    CHECK(movie);
    for (int t = 0, i = 0; t < s.frames; t++)
        for (int y = 0; y < s.height; y++)
            for (int x = 0; x < s.width; x++, i++) {
                double from = hypot(y - s.height / 2., x - s.width / 2.) < 6 ? cell * sin(t / 15.) : 0;
                movie[i] = (uint16_t)(int)rint((s.is_signed ? -100 : 500) + from + NOISE * gauss());
            }
    return movie;
}

static double value(const uint16_t *movie, size_t i, Shape s)
{
    return s.is_signed ? (int16_t)movie[i] : movie[i];
}

static double noise(const uint16_t *movie, Shape s, int from_column, int without_pixel)
{
    double sum = 0, n = 0;
    size_t pixels = (size_t)s.height * s.width;
    for (int t = 1; t < s.frames; t++)
        for (size_t i = 0; i < pixels; i++) {
            double d = value(movie, t * pixels + i, s) - value(movie, (t - 1) * pixels + i, s);
            if ((int)(i % s.width) >= from_column && (int)i != without_pixel)
                sum += d * d / 2, n++;
        }
    return sqrt(sum / n);
}

static void encode_block(NblEncoder *e, const uint16_t *movie, int frames, double target, Stream *to)
{
    int n = nbl_encode(e, movie, frames, target);
    CHECK(n > 0);
    to->packets = realloc(to->packets, (to->count + n) * sizeof *to->packets);
    CHECK(to->packets);
    for (int i = 0; i < n; i++) {
        size_t size;
        const uint8_t *data = nbl_packet(e, i, &size);
        Packet p = {malloc(size), size};
        CHECK(p.data);
        memcpy(p.data, data, size);
        to->packets[to->count++] = p;
    }
}

static Stream encode(const uint16_t *movie, Shape s, double target)
{
    Stream stream = {0};
    NblEncoder *e = nbl_encoder_new(s.height, s.width, s.is_signed);
    CHECK(e);
    encode_block(e, movie, s.frames, target, &stream);
    nbl_encoder_free(e);
    return stream;
}

static double stream_size(Stream s)
{
    double size = NBL_HEADER_SIZE;
    for (int i = 0; i < s.count; i++)
        size += s.packets[i].size + (s.packets[i].size > 127 ? s.packets[i].size > 16383 ? 3 : 2 : 1);
    return size;
}

static uint16_t *decode(Stream stream, Shape s)
{
    NblDecoder *d = nbl_decoder_new(s.height, s.width, s.is_signed);
    size_t pixels = (size_t)s.height * s.width;
    uint16_t *movie = malloc((samples(s) + NBL_GROUP * pixels) * sizeof *movie);
    CHECK(d && movie);
    int frames = 0;
    for (int i = 0; i < stream.count; i++) {
        int n = nbl_decode(d, stream.packets[i].data, stream.packets[i].size, movie + frames * pixels);
        CHECK(n >= 0 && (frames += n) <= s.frames);
        CHECK(!nbl_frames_left(d) == (i + 1 == stream.count || (stream.packets[i + 1].data[0] & NBL_BLOCK)));
    }
    CHECK(frames == s.frames);
    nbl_decoder_free(d);
    return movie;
}

static void free_stream(Stream s)
{
    for (int i = 0; i < s.count; i++)
        free(s.packets[i].data);
    free(s.packets);
}

static void check_size_noise_and_cell(const uint16_t *movie, Shape s, double cell, int from_column, int without_pixel)
{
    Stream stream = encode(movie, s, TARGET);
    double ratio = 2. * samples(s) / stream_size(stream);
    CHECK(ratio >= TARGET && ratio < 1.03 * TARGET);
    uint16_t *decoded = decode(stream, s);
    double kept = noise(decoded, s, from_column, without_pixel) / noise(movie, s, from_column, without_pixel);
    CHECK(fabs(kept - 1) < .02);
    double both = 0, power = 0, center = (s.height / 2) * (size_t)s.width + s.width / 2;
    for (int t = 0; t < s.frames && cell; t++) {
        double sum = 0, wave = sin(t / 15.);
        for (int k = -2; k <= 2; k++)
            for (int j = -2; j <= 2; j++)
                sum += value(decoded, t * (size_t)s.height * s.width + (size_t)center + k * s.width + j, s) / 25;
        both += (sum - (s.is_signed ? -100 : 500)) * wave, power += wave * wave;
    }
    CHECK(!cell || fabs(both / power / cell - 1) < .03);
    free(decoded);
    free_stream(stream);
}

static void test_movies(void)
{
    static const Shape shapes[] = {
        {304, 64, 64, 0}, {603, 45, 70, 1}, {104, 130, 140, 1}, {2000, 1, 96, 0}, {2000, 100, 1, 0}, {5001, 9, 5, 0},
    };
    for (size_t k = 0; k < sizeof shapes / sizeof *shapes; k++) {
        double cell = shapes[k].height > 20 && shapes[k].width > 20 ? 60 : 0;
        uint16_t *movie = make_movie(shapes[k], cell);
        check_size_noise_and_cell(movie, shapes[k], cell, 0, -1);
        free(movie);
    }
}

static void test_noise_of_two_files(void)
{
    Shape s = {200, 64, 64, 0};
    uint16_t *back[2];
    double both = 0, power[2] = {0};
    for (int k = 0; k < 2; k++) {
        uint16_t *movie = make_movie(s, 0);
        Stream stream = encode(movie, s, 60);
        back[k] = decode(stream, s);
        free_stream(stream);
        free(movie);
    }
    for (size_t i = 64 * 64; i < samples(s); i++) {
        double d[2];
        for (int k = 0; k < 2; k++) {
            d[k] = value(back[k], i, s) - value(back[k], i - 64 * 64, s);
            power[k] += d[k] * d[k];
        }
        both += d[0] * d[1];
    }
    CHECK(fabs(both / sqrt(power[0] * power[1])) < .01);
    free(back[0]);
    free(back[1]);
}

static void test_still_pixels(void)
{
    Shape s = {304, 64, 64, 0};
    uint16_t *movie = make_movie(s, 60);
    for (size_t i = 0; i < samples(s); i++)
        if (i % s.width < 32 || i / s.width % s.height == 5)
            movie[i] = i % s.width == 3 ? 65535 : 0;
    Stream stream = encode(movie, s, TARGET);
    uint16_t *decoded = decode(stream, s);
    for (size_t i = 0; i < samples(s); i++)
        CHECK(decoded[i] == movie[i] || (i % s.width >= 32 && i / s.width % s.height != 5));
    double kept = noise(decoded, s, 32, -1) / noise(movie, s, 32, -1);
    CHECK(fabs(kept - 1) < .02);
    free(decoded);
    free_stream(stream);

    memset(movie, 0, samples(s) * sizeof *movie);
    stream = encode(movie, s, TARGET);
    decoded = decode(stream, s);
    CHECK(!memcmp(decoded, movie, samples(s) * sizeof *movie));
    free(decoded);
    free_stream(stream);
    free(movie);
}

static void test_doubled_frames(void)
{
    Shape s = {304, 64, 64, 0};
    size_t pixels = (size_t)s.height * s.width;
    uint16_t *movie = make_movie(s, 60);
    for (int t = 1; t < s.frames; t += 2)
        memcpy(movie + t * pixels, movie + (t - 1) * pixels, pixels * sizeof *movie);
    check_size_noise_and_cell(movie, s, 60, 0, -1);
    free(movie);
}

static void test_outlier(void)
{
    Shape s = {304, 64, 64, 0};
    uint16_t *movie = make_movie(s, 60);
    int pixel = 5 * s.width + 5;
    movie[100 * s.height * s.width + pixel] = 65535;
    check_size_noise_and_cell(movie, s, 60, 0, pixel);
    free(movie);
}

static void test_number_outside_the_tables(void)
{
    Shape s = {60000, 4, 4, 0};
    uint16_t *movie = make_movie(s, 0);
    size_t at = 30000 * 16 + 5;
    movie[at] = 65535;
    Stream stream = encode(movie, s, 5);
    uint16_t *decoded = decode(stream, s);
    CHECK(decoded[at] > 64000);
    free(decoded);
    free_stream(stream);
    free(movie);
}

static void test_strong_drift(void)
{
    Shape s = {304, 64, 64, 0};
    size_t pixels = (size_t)s.height * s.width;
    uint16_t *movie = make_movie(s, 0);
    for (size_t i = 0; i < samples(s); i++)
        movie[i] += 200 * (i / pixels);
    Stream stream = encode(movie, s, TARGET);
    uint16_t *decoded = decode(stream, s);
    double sum = 0;
    for (size_t i = 0; i < samples(s); i++)
        sum += pow(value(decoded, i, s) - value(movie, i, s), 2);
    CHECK(sqrt(sum / samples(s)) < 2 * NOISE);
    free(decoded);
    free_stream(stream);
    free(movie);
}

static void test_large_frames(void)
{
    Shape s = {16, 500, 600, 0};
    uint16_t *movie = make_movie(s, 0);
    check_size_noise_and_cell(movie, s, 0, 0, -1);
    free(movie);
}

static int read_nothing(void *source, int frame, int y, int rows, uint16_t *to)
{
    (void)source, (void)frame, (void)y, (void)rows, (void)to;
    return -1;
}

static void test_blocks(void)
{
    CHECK(nbl_block_frames(512, 512, 10000) == 512 && nbl_block_frames(512, 512, 769) == 512);
    CHECK(nbl_block_frames(512, 512, 768) == 768 && nbl_block_frames(512, 512, 7) == 7);
    CHECK(nbl_block_frames(2048, 2048, 1000) == 256);
    Shape s = {300, 64, 64, 0};
    uint16_t *movie = make_movie(s, 60);
    NblEncoder *e = nbl_encoder_new(s.height, s.width, 0);
    CHECK(e && !nbl_encode(e, movie, s.frames, 4000) && !nbl_encode(e, movie, 7, TARGET));
    CHECK(nbl_encode_from(e, read_nothing, NULL, s.frames, TARGET) == -1);
    Stream stream = {0};
    encode_block(e, movie, 120, TARGET, &stream);
    encode_block(e, movie + (size_t)120 * s.height * s.width, 180, TARGET, &stream);
    uint16_t *decoded = decode(stream, s);
    CHECK(fabs(noise(decoded, s, 0, -1) / noise(movie, s, 0, -1) - 1) < .02);
    nbl_encoder_free(e);
    free(decoded);
    free(movie);
    free_stream(stream);
}

static void test_header(void)
{
    uint8_t h[NBL_HEADER_SIZE];
    int height, width, is_signed;
    nbl_write_header(h, 4096, 4096, 1);
    CHECK(h[4] == 3);
    CHECK(!nbl_read_header(h, &height, &width, &is_signed) && height == 4096 && width == 4096 && is_signed == 1);
    h[2] = 'C';
    CHECK(nbl_read_header(h, &height, &width, &is_signed));
    CHECK(!nbl_encoder_new(0, 5, 0) && !nbl_decoder_new(4097, 4096, 0) && !nbl_decoder_new(-1, -1, 0));
}

static int below(int n)
{
    return (int)(draw() * n);
}

static Packet damage(Packet p)
{
    int how = below(4), extra = 1 + below(9);
    size_t size = how == 0 ? (size_t)below((int)p.size) : how == 1 ? p.size + extra : p.size;
    Packet bad = {malloc(size), size};
    CHECK(bad.data || !size);
    for (size_t i = 0; i < size; i++)
        bad.data[i] = i < p.size && (how < 3 || !i) ? p.data[i] : below(256);
    for (int k = 0; how == 2 && k < 1 + extra % 3; k++)
        bad.data[below((int)size)] ^= 1 << below(8);
    return bad;
}

static double neighbour_correlation(const uint16_t *movie, Shape s)
{
    double both = 0, power = 0;
    size_t pixels = (size_t)s.height * s.width;
    for (size_t i = pixels; i + 1 < samples(s); i++) {
        double here = value(movie, i, s) - value(movie, i - pixels, s);
        both += here * (value(movie, i + 1, s) - value(movie, i + 1 - pixels, s)), power += here * here;
    }
    return both / power;
}

static void test_filters_of_large_frames(void)
{
    Shape s = {152, 512, 512, 0};
    size_t pixels = (size_t)s.height * s.width;
    uint16_t *movie = make_movie(s, 0);
    for (size_t i = 0; i + 1 < samples(s); i++)
        movie[i] = (movie[i] + movie[i + 1]) / 2;
    for (int t = 1; t < s.frames; t += 2)
        memcpy(movie + t * pixels, movie + (t - 1) * pixels, pixels * sizeof *movie);
    Stream stream = encode(movie, s, TARGET);
    uint16_t *decoded = decode(stream, s);
    CHECK(fabs(neighbour_correlation(decoded, s) / neighbour_correlation(movie, s) - 1) < .03);
    free(decoded);
    free_stream(stream);
    free(movie);
}

static void points_of_first_band(Stream stream, int point[43])
{
    const uint8_t *in = stream.packets[0].data + 35;
    for (int i = 0; i < 43; i++) {
        int v = 0, shift = 0;
        do
            v |= (*in & 127) << shift, shift += 7;
        while (*in++ & 128);
        point[i] = i ? point[i - 1] + v : v & 1 ? -(v / 2) - 1 : v / 2;
    }
}

static void test_points_of_a_negative(void)
{
    Shape s = {64, 40, 40, 1};
    int point[43], mirrored[43];
    uint16_t *movie = make_movie(s, 0);
    Stream stream = encode(movie, s, TARGET);
    points_of_first_band(stream, point);
    free_stream(stream);
    for (size_t i = 0; i < samples(s); i++)
        movie[i] = -movie[i];
    stream = encode(movie, s, TARGET);
    points_of_first_band(stream, mirrored);
    for (int i = 0; i < 43; i++)
        CHECK(abs(point[i] + mirrored[42 - i]) <= 1);
    free_stream(stream);
    free(movie);
}

static void test_damage(void)
{
    Shape shapes[] = {{28, 40, 50, 0}, {16, 130, 140, 1}};
    int refused = 0, wrong = 0;
    for (int k = 0; k < 2; k++) {
        Shape s = shapes[k];
        size_t pixels = (size_t)s.height * s.width;
        uint16_t *movie = make_movie(s, 400), *frames = malloc(NBL_GROUP * pixels * sizeof *frames);
        Stream stream = encode(movie, s, 10);
        uint16_t *good = decode(stream, s);
        NblDecoder *d = nbl_decoder_new(s.height, s.width, s.is_signed);
        CHECK(frames && d);
        for (int j = 0; j < DAMAGED_STREAMS / 2; j++) {
            int hit = below(2) ? 0 : below(stream.count), bad = 0, at = 0, differs = 0;
            for (int i = 0; i < stream.count; i++) {
                Packet p = i == hit ? damage(stream.packets[i]) : stream.packets[i];
                int n = nbl_decode(d, p.data, p.size, frames);
                if (i == hit)
                    free(p.data);
                CHECK(!bad || n < 0);
                bad |= n < 0;
                for (size_t m = 0; n > 0 && at + n <= s.frames && m < n * pixels; m++)
                    differs |= frames[m] != good[at * pixels + m];
                at += n > 0 ? n : 0;
            }
            refused += bad;
            wrong += !bad && differs;
            for (int i = 0; i < 2; i++)
                CHECK(nbl_decode(d, stream.packets[i].data, stream.packets[i].size, frames) == i * NBL_GROUP);
            CHECK(!memcmp(frames, good, NBL_GROUP * pixels * sizeof *frames));
        }
        for (int hit = 0; hit < 2; hit++) {
            Packet p = stream.packets[hit];
            if (hit)
                CHECK(!nbl_decode(d, stream.packets[0].data, stream.packets[0].size, frames));
            p.data[1] ^= 1;
            CHECK(nbl_decode(d, p.data, p.size, frames) == -1);
            CHECK(nbl_decoder_last_error(d) == NBL_BAD_CRC);
            p.data[1] ^= 1;
            CHECK(nbl_decode(d, stream.packets[1].data, stream.packets[1].size, frames) == -1);
            CHECK(nbl_decoder_last_error(d) == NBL_ERROR);
            CHECK(!nbl_decode(d, stream.packets[0].data, stream.packets[0].size, frames));
            CHECK(nbl_decoder_last_error(d) == NBL_OK);
            uint8_t flags = p.data[0];
            p.data[0] ^= NBL_CRC;
            CHECK(nbl_decode(d, p.data, p.size, frames) == -1);
            CHECK(nbl_decoder_last_error(d) == NBL_BAD_CRC);
            p.data[0] = flags;
        }
        nbl_decoder_free(d);
        free(good), free(frames), free(movie);
        free_stream(stream);
    }
    CHECK(!wrong);
    printf("nbl_test: %d damaged streams, %d refused, %d gave wrong frames that were not\n", DAMAGED_STREAMS, refused, wrong);
}

int main(void)
{
    test_header();
    test_blocks();
    test_movies();
    test_noise_of_two_files();
    test_still_pixels();
    test_doubled_frames();
    test_outlier();
    test_number_outside_the_tables();
    test_strong_drift();
    test_large_frames();
    test_filters_of_large_frames();
    test_points_of_a_negative();
    test_damage();
    puts("nbl_test: ok");
    return 0;
}
