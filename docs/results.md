# Results

These results apply to the 0.1.0 encoder. Version 0.2.0 includes checksums in the size budget, which can change the lossy reconstruction. It has not been benchmarked here.

All numbers are from the 40 test recordings of [CaVaBench](https://github.com/XHCFS/cavabench), 33 from photomultipliers and 7 from cameras, unless another source is named. The codec was tuned on other recordings. An earlier design had been run on the same 40 once before and failed one condition.

## 20 times smaller, under the fair rule

Each entry is the median over recordings of the decoded movie's value less a second recording's, with its 95% bootstrap interval. Higher is better. *Used* is the number of recordings on which the original has the cells that a measure needs. A measure fails when the lower end of its interval is below the limit.

| Program | Measure | Used | 20 times smaller | 40 times smaller | Limit |
|---|---|---:|---|---|---:|
| CaImAn | cells found again | 29 | 0.082 (0.000 to 0.367) | **fails**, 0.000 (-0.152 to 0.033) | -0.02 |
| CaImAn | new cells | 29 | 0.146 (0.000 to 0.489) | 0.000 (0.000 to 0.200) | -0.02 |
| CaImAn | trace correlation | 26 | 0.196 (0.135 to 0.280) | 0.168 (0.076 to 0.244) | -0.005 |
| CaImAn | event F1 | 26 | 0.164 (0.125 to 0.225) | 0.144 (0.027 to 0.204) | -0.02 |
| Suite2p | cells found again | 25 | 0.003 (0.000 to 0.032) | **fails**, 0.000 (-0.145 to 0.000) | -0.02 |
| Suite2p | new cells | 25 | 0.247 (0.141 to 0.407) | 0.272 (0.206 to 0.476) | -0.02 |
| Suite2p | trace correlation | 19 | 0.453 (0.377 to 0.721) | 0.321 (0.169 to 0.569) | -0.005 |
| Suite2p | event F1 | 19 | 0.056 (0.016 to 0.218) | **fails**, -0.123 (-0.162 to 0.054) | -0.02 |
| Same masks | trace correlation | 25 | 0.361 (0.306 to 0.813) | 0.295 (0.202 to 0.654) | -0.005 |
| | times smaller than raw | 40 | 20.01 | 40.03 | 20 |

All ten conditions hold at 20 times, and three fail at 40 times.

**It held under a stricter check.** A first run had the noise of the simulated second recordings too strong on 17 of the 40, which made the rule too lenient there. Repeated with corrected noise, the store again met all ten conditions at 20 times, and a separate program reached the same verdict.

- **Few cells.** Suite2p accepted no cell in 15 of the 40 originals and CaImAn none in 11. Where CaImAn accepted any, the median was 3.
- **Groups.** The 31 two-photon recordings alone and the 7 camera voltage recordings alone each hold eight of the nine measures and miss the cells that CaImAn finds again. The lower ends of their intervals are -0.056 and -0.027. So there is no claim for either kind of microscope alone.
- **Noise.** The noise of a pixel stayed within 0.7% of the original on 39 of the 40.
- **Weak cells.** In simulated movies a cell with a peak of 0.7 times the pixel noise lost 13 to 15% of its height when it was small or on the corner of a patch. At 1.5 times the noise only a small cell on a corner lost height, 9%.

## Exact

All 40 came back bit for bit. The median recording is 1.87 times smaller than raw, against 1.83 for JPEG XL at effort 7, the best of the other eight compressors.

Recording by recording, against the best of the others each time, ours is a median 1.01 times smaller (95% interval 0.99 to 1.02, range 0.92 to 1.09) and the smaller one on 25 of 40. So the size is that of JPEG XL, and the gain is speed.

## Speed

Million pixels per second of processor time on one core of an AMD EPYC server that did other work at the same time, files read from and written to disk.

| | Writes | Reads |
|---|---:|---:|
| Exact, all 40 recordings | 50 | 45 |
| JPEG XL, effort 1, the same 40 | 18 | 20 |
| JPEG XL, effort 7, the first 4 million pixels of each | 0.9 | 6 |
| 20 times smaller, one recording of 512 by 512 pixels | 13.6 | 56.3 |

At effort 1 the files of JPEG XL are a median 3% larger than ours. On pieces of 4 million pixels ours writes 17 million pixels per second and JPEG XL at effort 1 writes 12 million, because part of the work is done once per file. A microscope with 512 by 512 pixels and 30 frames per second makes 7.9 million.

The exact mode needs at most 12 MB of memory, and the 20 times mode needed 116 MB on that recording.
