# NBC3, a lossless format for microscope recordings

A recording is a sequence of frames of 16-bit samples, all of the same height and width, at most 2^24 pixels each. A stream is a header of 16 bytes and one packet per frame. The stream does not store the size of a packet, the file or container around it does.

The decoder uses integers only. All numbers wider than a byte are little-endian. `/` rounds down and `>>` is an arithmetic shift (it rounds down for negative values). Pixels are in raster order, row by row from the top, each row from the left. Pixel `i` is at row `y` and column `x`, with `i = y * width + x`.

## Header

| bytes | content |
|---|---|
| 0-3 | the letters `NBC3` |
| 4-7 | flags, bit 0 for signed samples and bit 1 for mandatory packet checksums, all other bits zero |
| 8-11 | height |
| 12-15 | width |

Signed samples are coded as `sample XOR 0x8000`, which maps -32768 to 0 and 32767 to 65535. Everything below works on these unsigned values, from 0 to 65535. The decoder applies the XOR again on output.

## File of the command line tool

The header, then for each frame the size of its packet and the packet. The size takes 1 to 4 bytes: each holds 7 bits, the lowest 7 first, and the high bit is set in every byte but the last. The number of frames is not stored, so a file cut short after a whole packet is a valid shorter recording.

## Packet checksum (both formats)

Since secondtake 0.2.0, writers set bit 1 (`0x02`) of byte 4 in the 16-byte header of both NBC3 and NBL1. The 0.1 decoders reject these headers because they only accept 0 or 1 in bytes 4–7.

In a marked stream every packet must have both high bits set in its first byte (`0xc0`). The packet ends with a four-byte little-endian CRC-32C (Castagnoli). Its size includes these four bytes. This applies to NBC3 frames, NBL1 blocks and groups, and the NBC3 frames inside a block.

Start with `0xffffffff`. Feed the 16 header bytes, then the packet from its first byte (including both high bits) up to but excluding the CRC. Omit the packet size. For an embedded NBC3 frame use the implied NBC3 header with signed samples, the checksum flag from the NBL1 header and the dimensions of the embedded movie, after stacking if applicable. For each byte XOR it into the low byte of the register, then repeat eight times the following step. Shift the register right by one, filling with zero, and XOR in `0x82f63b78` if the bit shifted out was 1. Complement the final 32 bits. The check value for the nine ASCII bytes `123456789` alone is `0xe3069283`.

Verify the checksum before decoding the packet. Refuse a missing or incorrect checksum, even when both high bits have been cleared. In an unmarked 0.1 stream both high bits must be clear and there is no CRC. The packet descriptions below exclude the two high bits and the four checksum bytes.

The check covers the compressed bytes and header, including the signed flag. It does not cover the container, packet order, a header with no packets or the loss of entire packets. Check the expected shape separately when known.

## Packet

| bytes | content |
|---|---|
| 1 | flags: 1 = key frame, 2 = new neighbour weights. Other bits are 0 |
| 20, only with flag 2 | 10 weights as signed 16-bit numbers, in units of 1/4096 |
| the rest | the pixels |

The first packet is a key frame. A key frame starts the model afresh: nothing from earlier packets is used after it, and the weights are switched off until a packet brings new ones. A key frame may carry weights itself, they apply from the next frame on. In other frames new weights apply to the frame that carries them and to those after it.

## Key frame

Each pixel is predicted from its neighbours in the same frame and the difference is stored with an adaptive Golomb-Rice code.

**Prediction.** With `a` the pixel to the left, `b` the one above and `c` the one above left:

- `c >= max(a, b)`: the prediction is `min(a, b)`
- `c <= min(a, b)`: it is `max(a, b)`
- otherwise `a + b - c`

In the first row it is `a`, in the first column `b`, and 0 for the very first pixel.

**Difference.** `r = pixel - prediction`, brought into -32768 to 32767 by adding or subtracting 65536. The decoder computes `pixel = (prediction + r) mod 65536`. `r` is stored as `u = 2 * r` when it is not negative and `u = -2 * r - 1` when it is.

**Parameter.** Two numbers follow the size of the differences: `sum = 64` and `count = 1` at the start of the frame. For each pixel, `k` is the smallest number from 0 with `count * 2^k >= sum`. After the pixel, `sum` grows by `|r|` and `count` by 1, and when `count` reaches 64 both are halved (`sum = sum / 2`, `count = 32`).

**Bits.** Bits fill each byte from the lowest bit up, and the lowest bit of a number comes first. With `q = u / 2^k`:

- `q < 16`: `q` zeros, a one, then the `k` low bits of `u`
- otherwise: 16 zeros, then the 16 bits of `u`

The unused high bits of the last byte are 0.

## Model

The other frames are coded with a model that encoder and decoder update in the same way. `T` is the number of frames since the key frame, so 1 for the frame after it.

**Window.** `sum[i]` is the sum of pixel `i` over the last `n = min(T, 8)` frames, the key frame included. The mean is `mean[i] = (sum[i] + n / 2) / n`.

**Bins.** The key frame sorts the values 0 to 65535 into 64 bins of brightness. Let `s[0] <= s[1] <= ...` be the `N` pixels of the key frame in order of value. For `k` from 1 to 63:

- `place = k * (N - 1)`, `j = place / 64`, `f = place mod 64`
- `edge[k] = s[j] + ((s[min(j + 1, N - 1)] - s[j]) * f + 63) / 64`

The bin of a value `v` is the number of edges that are `<= v`.

**Symbols.** The difference `r` between a pixel and its prediction gives symbol `r + 1023` when it lies in -1023 to 1023, and symbol 2047, the escape, otherwise. That makes 2048 symbols.

**Counts.** Each bin has one count per symbol. A key frame sets every count to 1. Then each of its pixels adds 16 to one count: the bin is the one of its prediction in the key frame, and the symbol the one of `pixel - prediction`, without adding or subtracting 65536. Each pixel of the other frames adds 16 to the count of its symbol in the bin of its mean. The tables below are built before the frame, so the counts of a frame only matter from the next one on.

**Tables.** Before each frame that is not a key frame, for each bin, with `total` the sum of its counts:

1. When `total > 2^31`, every count becomes `(count + 1) / 2`, `total` is summed again and the table is built in step 3 whatever step 2 says.
2. When the bin has a table since the key frame, and `built` was `total` at that time, the old table stays if `(total - built) * 32 < total`.
3. Otherwise the frequency of each symbol is `1 + count * (2^20 - 2048) / total`, computed with 64 bits. What is missing to a sum of 2^20 is added to the symbol with the largest count, the first one when several are equal.

`start[s]` is the sum of the frequencies of the symbols before `s`.

## Prediction in the other frames

Without weights the prediction of pixel `i` is `mean[i]`.

With weights `w[0]` to `w[9]`, let `change[j] = pixel[j] - mean[j]` in the present frame, `p1` the frame before it and `p2` the one before that. All pixels used are already decoded. A value is 0 when a pixel it needs lies outside the frame, and `f[7]` is 0 when `T` is 1.

| | value |
|---|---|
| `f[0]` | `change` one to the left |
| `f[1]` | `change` two to the left |
| `f[2]` | `change` one above |
| `f[3]` | `change` two above |
| `f[4]` | `change` above left |
| `f[5]` | `change` above right |
| `f[6]` | `p1[i] - mean[i]` |
| `f[7]` | `p2[i] - mean[i]` |
| `f[8]` | `p1 - mean` one above |
| `f[9]` | `p1 - mean` one to the left |

`mean` is always the one of the present frame. The prediction is `mean[i] + ((w[0] * f[0] + ... + w[9] * f[9] + 2048) >> 12)`, limited to 0 to 65535. The sum needs more than 32 bits.

## Pixels of the other frames

One rANS block (range asymmetric numeral system) holds the whole frame. It starts with the state, in `5 + (size - 5) mod 4` bytes, where `size` is the size of the block. 32-bit words fill the rest.

For each pixel, with the table of the bin of `mean[i]`:

1. `slot = state mod 2^20`. The symbol `s` is the one with `start[s] <= slot < start[s] + frequency[s]`.
2. `state = frequency[s] * (state / 2^20) + slot - start[s]`, then refill.
3. For the escape: `low = state mod 2^10`, `state = state / 2^10`, refill, `high = state mod 2^7`, `state = state / 2^7`, refill. Then `r = high * 1024 + low - 65535`. For other symbols `r = s - 1023`.
4. The pixel is the prediction plus `r`.

Refill: when `state < 2^31` and words are left, `state = state * 2^32 + next word`. The state always fits in 64 bits.

The encoder starts from the state 2^16 and codes the pixels from the last to the first, so the decoder ends with the state 2^16 and no word left.

## Damaged streams

A decoder refuses a packet when

- it is empty, a flag other than 1 and 2 is set, or it ends too early
- it is not a key frame and no key frame came before it, or a packet was refused since the last key frame
- in a key frame, `u` is above 65535, a whole byte is left over, or an unused bit is not 0
- in another frame, a pixel lies outside 0 to 65535, a word is left over, or the last state is not 2^16

A damaged key frame or a change to the weights in a legacy packet can still give wrong pixels without an error.

## How the encoder of this library finds the weights

This is not part of the format, any weights decode. The encoder solves the least-squares problem `change[i] = w[0] * f[0] + ... + w[9] * f[9]` over all pixels of frames 8 to 108. Each weight is rounded to 1/4096 and limited to 16 bits. While it collects these frames, it also estimates the bits each of them needs without weights and with the weights found so far. It sends the weights only when the estimate is lower with them. A neighbour that brings nothing new gets weight 0, like the pixel above in a line scan with one row.

## Example

Two unsigned frames of 2 x 3 pixels, `100 101 99 / 102 100 98` and `101 100 99 / 100 103 97`, as the command line tool stores them:

```
4e 42 43 33 02 00 00 00 02 00 00 00 03 00 00 00   NBC3, unsigned with CRC, height 2, width 3
0b c1 88 14 1c 12 87 01 c0 dc 96 67               11 bytes, key frame with CRC
0f c0 98 fb 67 08 a5 03 b8 0f e8 90 d7 c0 65 4f   15 bytes, 6 bytes of state, one word and CRC
```

# NBL1, the lossy format

NBL1 stores a recording in a size chosen beforehand. Every sample is kept as a whole number of large steps, and the strong signals of the cells are stored apart from the noise. The side parts of a block are small NBC3 movies, so a decoder of NBL1 needs one of NBC3.

A stream is a header and then blocks. The block packet says how many frames follow, so a decoder can tell when packets are missing at the end of a block, but not when whole blocks are. The header is that of NBC3 with the letters `NBL1`. A block is one block packet and then one group packet for every 8 frames, the last one for the 1 to 8 frames left. The file of the command line tool stores the size before every packet as above.

A *number* below is an unsigned integer in 1 to 5 bytes, written like the size of a packet. A *float* is an IEEE 754 number of 32 bits. The frame is cut into patches of 32 x 32 pixels from the top left, those at the right and lower edge can be smaller. Patches are in raster order. A strip is 32 pixel columns wide, the last one can be narrower.

## Block packet

| bytes | content |
|---|---|
| 1 | flags: 1 always, 2 = linear values, 4 = no projection |
| 4 | seed of the block, any number |
| 4 | frames `T` in the block, at most 2^20 |
| 16 | the steps of bands 0 to 3, floats from 1/64 to 65536 |
| 10 | the shares of bands 0 to 4, unsigned 16-bit, in units of 1/65535 |
| numbers | 43 points for each band that has a frame, in units of 1/256 |
| 10 for each strip, then 6 | filter 1: three taps along x (signed 16-bit, in units of 1/4096) and a gain (float) for each strip, then three taps along y |
| the same | filter 2 |
| 4 | mean step, float |
| 4 | mean start, signed 32-bit |
| movie | noise level of each pixel, one frame |
| movie | mean of each pixel, one frame |
| movie | only when there are still pixels: their values in raster order, one frame of height 1 |
| 4 | model unit, float |
| numbers | the number of components of each patch |
| 1, then movie | only when there is a component: the time courses, `T` frames of height 1 with a column for each component |
| 1, then movie | only when there is a component: the footprints, a frame of 32 x 32 for each component |

**Points.** The first point `p` of a band is stored as `2 * p`, or `-2 * p - 1` when it is negative. The others are stored as the difference to the one before. No point is beyond 2^28.

**Movies.** Each frame is the size of an NBC3 packet, as a number, and the packet. There is no NBC3 header: height and width are known and the samples are signed. The means and still values are read as unsigned from the same 16 bits. The byte before the last two movies is 0, or 1 when the frames are stacked into a single tall frame.

**Order of components.** Patch by patch. In a footprint, pixel `(y, x)` of the patch is at row `y` and column `x`. What lies outside the frame is 0.

## Values both ends derive

All of this uses 64-bit floating point, and results that are kept for the pixels are rounded to 32 bits.

- A noise level of -17 marks a still pixel: it has the same value in every frame of the block. Other levels give the noise `sd = 2^(level / 8)`, from -16 to 136.
- The mean of a pixel is `(mean start + mean) * mean step`.
- A component has the footprint `u = unit * footprint` and the time course `v = time course / length(footprint)`, with `length` the square root of the sum of squares.
- The orthonormal footprints `q` of a patch come from its footprints in their order, each made orthogonal to those before (Gram-Schmidt, done twice) and then scaled to length 1. One that keeps less than 1/1000 of its length is set to 0 and does not count.
- The factor of a patch and band is `1 / sqrt(max(1 - n / live * (1 - share), 1e-6))`, with `n` the number of footprints `q` that count and `live` the pixels of the patch that are not still.

**Curve.** The curve of a band is its distribution. `x[0]` to `x[42]` are the points and `z[0]` to `z[42]` their places on the scale of the normal distribution. `N` is `Phi`, the share of the normal distribution below a place.

- The 43 shares are `e`, then 1e-5, 1e-4, 3e-4, 1e-3, 3e-3, .01, .02, .035, .06, .09, .13, .17, .21, .25, .29, .33, .37, .41, .45, .48, then .5, and then one minus the same in reverse. `e` is the smaller of 0.5e-5 and `0.5 / count`, with `count` the values in the band: its frames times the pixels that are not still.
- `z[i]` is the place with `N(z[i])` equal to the share.
- Between two points `z` is a straight line. Below `x[0]` its slope is `(z[1] - z[0]) / (x[1] - x[0] + .01)`, above `x[42]` it is `(z[42] - z[41]) / (x[42] - x[41] + .01)`. When several points are equal, the last one counts from there on.
- `F(u) = N(z(u))` is the share of the band below `u`.

**Offsets.** Offset `j`, from 0 to 31, is `off = (j + .5) / 32 - .5`.

**Numbers of a band.** With `D` its step, the known whole numbers are `low` to `high`. First `low = floor(x[0] / D - .5)`, `high = ceil(x[42] / D + .5)` and `middle = floor(x[21] / D + .5)`. Then `low` is raised to at least `middle - 127` and `high` lowered to at most `middle + 127`. That makes `n = high - low + 1` symbols, and symbol `n` is the escape for all other numbers.

**Tables.** For each offset, the probability of number `k` is `F((k - off + .5) * D) - F((k - off - .5) * D)`, and that of the escape is one minus the share between both ends. Each is raised to at least 2^-20. With `sum` their sum, the frequency is `1 + floor(p / sum * (2^20 - n - 1))`. What is missing to 2^20 is added to the symbol with the largest probability, the first one when several are equal.

**Values.** Number `k` at offset `off` has the centre `y = (k - off) * D`. With flag 2 it decodes to `y / sqrt(1 + D * D / 12)`. Without it, `P` is the mean of `F` between `y - D / 2` and `y + D / 2`, computed from the integral of `F` and not from samples. The value is the place on the curve with `F(value) = P`. It is `x[0]` when `P` is not above `N(z[0])`, and `x[42]` when it is not below `N(z[42])`.

## Group packet

| bytes | content |
|---|---|
| 1 | 0 |
| the rest | the whole numbers of the group |

Each pixel has 8 places in a group. In a full group, place 0 belongs to band 0 (the means of 8 frames), place 4 to band 1 (differences over 8 frames), places 2 and 6 to band 2 (over 4 frames), and places 1, 3, 5 and 7 to band 3 (over 2 frames). A last group with `m` < 8 frames uses places 0 to `m - 1`, all of band 4, which has the step of band 2.

**Offsets.** Place `c` of pixel `i` has index `8 * i + c`. Number `index / 12` of a splitmix64 generator holds it in bits `5 * (index mod 12)` and the four above. Its start is `seed of the block * 2^32 + group`, with groups counted from 0 in the block. Number `m` of the generator is computed modulo 2^64: `a = start + (m + 1) * 0x9E3779B97F4A7C15`, `a = (a XOR a >> 30) * 0xBF58476D1CE4E5B9`, `a = (a XOR a >> 27) * 0x94D049BB133111EB`, `a = a XOR a >> 31`, with shifts that fill in zeros. Still pixels use up their offsets too.

**Coder.** The rANS of NBC3 with fixed tables. Frames under 16384 pixels have one state, stored as there. Others have four, stored first with 8 bytes each. Place `c` uses state `c mod 4`. All states take their words from the same sequence. For each pixel in raster order that is not still, for each place from 0:

1. `slot = state mod 2^20` gives the symbol from the table of the band and the offset, and the state changes and refills as in NBC3.
2. For the escape, `low = state mod 2^16`, `state = state / 2^16`, refill, then `high` in the same way. The number is `high * 2^16 + low`, read as signed.

The encoder starts one state from 2^16, and four from 2^31 each. Four states share the words, so none of them may fall below 2^31 and take a word that belongs to another. The decoder must end where the encoder started, with no word left.

**Back to samples.** The places of still pixels are 0 before and after every step, and count as 0 wherever a filter reads them. Pixels outside the frame are 0.

1. Undo filter 2. First along y, from the top: `p = p * gain - y3 * p(y - 3) - y2 * p(y - 2) - y1 * p(y - 1)`, with the gain of the strip. Then along x, from the left: `p = p - x3 * p(x - 3) - x2 * p(x - 2) - x1 * p(x - 1)`, with the taps of the strip that `x` is in.
2. Unless flag 4 is set, for each patch with a component and each place: subtract `q * (sum of q * p)` for all footprints `q` at once, then multiply by the factor of the patch and the band.
3. In a full group, undo the Haar transform: `(a, b)` becomes `((a + b) * h, (a - b) * h)`, with `h` the square root of 1/2, for the places (0, 4), (4, 6), (0, 2), (6, 7), (4, 5), (2, 3), (0, 1) in this order. Now place `c` is frame `c` of the group.
4. Add `u * v` of each component.
5. Undo filter 1 in the same way as filter 2.
6. The sample is `p * sd + mean`, limited to the range of the samples and rounded to the nearest whole number. A still pixel has its stored value.

## Same samples on every machine

`nbl.c` computes `N` and its inverse from + - * / and square roots alone, in a fixed order, and the steps above with 32-bit floats. Built without fast-math and with `-ffp-contract=off`, it gives the same samples everywhere. A decoder with another normal distribution or another order of the sums can differ by one count in a few samples. A frequency of the tables could then differ too, which spoils the rest of the group, so a decoder should compute `N` to at least 14 digits.

## Damaged streams

A decoder refuses a packet that ends too early or too late, has a value outside the ranges above, or does not end in the starting states. After that it refuses everything up to the next block packet. The [packet checksum](#packet-checksum-both-formats) protects the block and each group separately. Damage to a legacy block packet can give wrong samples without an error.

## How the encoder of this library works

None of this is part of the format.

- Blocks hold 256 MB of samples, or 256 frames when that is more, so with frames above 1 MB a block is larger than 256 MB. They are a multiple of 8 frames long. The last one is between half as long and one and a half times as long. For this rule a frame counts as at least 1024 pixels.
- The seed of a block is a hash of its samples. Recordings stored apart then have different offsets, and their noise averages out as in the originals.
- The noise of a pixel comes from the differences between frames, and the taps from the mean products of neighbours in at least 256 of these differences, or in all when there are fewer.
- The first and the last point of a band are its smallest and its largest value. The others are the values at their shares of the sorted band, on a straight line between the two neighbours.
- The components of a patch are the singular vectors of its filtered movie above `1.02 * (sqrt(T) + sqrt(live))^2`, the edge that white noise reaches. Their footprints are rounded to the unit. The unit starts at 1 and grows by 15% until the components take no more than a third of the size and no more than 128 MB, and those below `unit^2` times the edge are left out. A component too strong for 16 bits is split into several with the same time course.
- The steps are 1.7, 2.3, 3.4 and 4.8 times one scale, the smallest from 0.2 to 40 that reaches the size. The command line tool writes the recording as NBC3 when none does, or when NBC3 already reaches the size with weights that start at frame 109. The file it then writes has them from frame 1 on and is smaller, by about 2% with 1000 frames and by up to 11% with fewer than 150.
