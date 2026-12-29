# Questions

## When should I not use it?

- **Do not delete raw data on the strength of the 20 times mode.** The result holds for the typical recording of a collection, not for every single recording. Use the exact mode for an only copy.
- **Not the lossy mode when you study weak signals**, such as cells below the noise of a pixel, neuropil, or activity spread over the whole image. Weak cells lose height.
- **Not the lossy mode when the brightness of the lamp or laser changes** during the recording. Each pixel has one noise level for a whole block of 256 MB of samples, about 500 frames of 512 by 512 pixels, so the dark part comes back with too much noise. Flicker of the whole image makes the loss larger.
- **Not the lossy mode on very dim unsigned recordings.** Samples cannot go below 0, so such a movie comes back brighter and with less noise.
- **Not the lossy mode on averaged or denoised movies.** The lossy tests included motion-corrected and registered series: the Allen tuning movie is MotionCorrectedTwoPhotonSeries, and the ten GENIE test movies are Registered movie 0.
- Not for color, floating point, 8-bit movies or single images.

## Why 20 times and not more?

The size of 40 times failed with the first noise and was not tested with the corrected noise. The package takes any ratio, but 20 is the size that was tested and held.

## Is the exact mode smaller than JPEG XL?

No, it is the same size, a median 1.01 times smaller. It is faster, 50 against 18 million pixels per second for writing.

## My file is not 20 times smaller. Why?

The movie is very short, or it cannot be made that small. It was then stored without loss. In Zarr, a last chunk with few frames is less than 20 times smaller.

## Does it work on Windows?

It has not been tried.

## Can I read the files in ten years?

[File formats](formats.md) describes every byte, and the C library has no dependencies. A version 0.x may change the formats, so note the version you used, and the [changelog](https://github.com/XHCFS/secondtake/blob/main/CHANGELOG.md) will say so.

## Do two machines decode the same movie?

Yes, when the library is built with `-ffp-contract=off` and without `-ffast-math`, as the package and the Makefile do. Files written on one machine decoded to the same movies on another for all 19 recordings that were compared.
