# Results

These results apply to the 0.1.0 encoder, on noisier copies (A1) of the recordings. Version 0.2.0 includes checksums in the size budget, which can change the lossy reconstruction. It has not been benchmarked here.

All numbers are from the 40 test recordings of [CaVaBench](https://github.com/XHCFS/cavabench), 33 from photomultipliers and 7 from cameras, unless another source is named. The codec was tuned on other recordings. An earlier design had been run on the same 40 once before and failed one condition. The held-out lossy test compressed A1, the acquired movie plus a noise draw, so A1 has twice the noise variance of the recording. Every store was built from A1 and compared with A1.

## 20 times smaller, under the fair rule

Each entry is the median over recordings of the store's value less the mean of two independent second recordings, with its 95% bootstrap interval. Higher is better. *Used* is the number of recordings on which the original has the cells that a measure needs. A measure fails when the lower end of its interval is below the limit.

| Program | Measure | Used | 20 times smaller | Limit |
|---|---|---:|---|---:|
| CaImAn | cells found again | 31 | 0.000 (0.000 to 0.250) | -0.02 |
| CaImAn | new cells | 31 | 0.250 (0.104 to 0.424) | -0.02 |
| CaImAn | trace correlation | 25 | 0.193 (0.092 to 0.275) | -0.005 |
| CaImAn | event F1 | 25 | 0.177 (0.151 to 0.249) | -0.02 |
| Suite2p | cells found again | 26 | 0.002 (0.000 to 0.103) | -0.02 |
| Suite2p | new cells | 26 | 0.305 (0.144 to 0.493) | -0.02 |
| Suite2p | trace correlation | 21 | 0.504 (0.351 to 0.723) | -0.005 |
| Suite2p | event F1 | 21 | 0.045 (0.000 to 0.178) | -0.02 |
| Same masks | trace correlation | 26 | 0.331 (0.250 to 0.824) | -0.005 |
| | times smaller than raw | 40 | 20.01 | 20 |

All ten conditions hold at 20 times. A second program for the verdict gave the same result. The size of 40 times failed with the first noise and was not run again with the corrected noise.

- **Few cells.** Suite2p accepted no cell in 14 of the 40 originals and CaImAn none in 9. Where CaImAn accepted any, the median was 3.
- **Groups.** The two-photon recordings meet all ten conditions at overlap 0.8. The 7 camera voltage recordings miss two CaImAn conditions, the cells CaImAn finds again and its new cells.
- **Overlap.** Both cells-found-again conditions miss at overlap 0.5.
- **Noise.** The noise of a pixel stayed within 0.6% of the original on 39 of the 40.
- **Weak cells.** In simulated movies a cell with a peak of 0.7 times the pixel noise lost 13 to 15% of its height when it was small or on the corner of a patch. At 1.5 times the noise only a small cell on a corner lost height, 9%.

The first-noise reading is historical and lives in cavabench results/historical.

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
