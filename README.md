<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/banner-dark.png">
  <img src="docs/assets/banner-light.png" alt="secondtake. Brain imaging movies, 20 times smaller, as close to the original as a second recording.">
</picture>

# secondtake

secondtake stores calcium and voltage imaging movies 20 times smaller than raw, or bit for bit in about half the size.

**Results measured with 0.1.0.** At 20 times smaller, on 40 held-out public recordings, Suite2p, CaImAn and a fixed-mask analysis found the typical decoded recording no further from the original than a second recording of the same activity. [It has limits](#limits), read them before you delete raw data.

```python
import numpy as np
import secondtake

movie = np.load("movie.npy")  # int16 or uint16, (frames, height, width)
data = secondtake.encode(movie, ratio=20)  # without a ratio every bit is kept
back = secondtake.decode(data)
```

```sh
pip install git+https://github.com/XHCFS/secondtake
```

It needs Python 3.12 or newer and a C compiler, on Linux or macOS. Add Zarr and NWB with `pip install "secondtake[nwb] @ git+https://github.com/XHCFS/secondtake"`.

[Getting started](docs/index.md) · [Guide](docs/guide.md) · [The fair rule](docs/fair-rule.md) · [Results](docs/results.md) · [API](docs/api.md) · [File formats](codec/FORMAT.md) · [Questions](docs/questions.md) · [Paper][paper]

## Which mode

| | Exact | 20 times smaller |
|---|---|---|
| Call | `encode(movie)` | `encode(movie, ratio=20)` |
| Size | median 1.87 times smaller than raw on 40 recordings | 20 times smaller than raw |
| What comes back | every bit | a movie with the same noise level and the signals of the cells |
| Use it for | the only copy of a recording | sharing, reanalysis, a second copy |

The exact mode is as small as JPEG XL (median 1.01 times smaller) and faster. It wrote 50 million pixels per second of processor time over the 40 recordings, and JPEG XL at its fastest setting wrote 18 million. The 20 times mode wrote 13.6 and read 56.3 million on a recording of 512 by 512 pixels, where 30 frames per second need 7.9 million.

## Zarr

```python
import zarr
from secondtake.zarr import SecondtakeCodec

zarr.create_array(
    "movie.zarr",
    data=movie,
    chunks=(1000, *movie.shape[1:]),
    serializer=SecondtakeCodec(ratio=20),
    compressors=zarr.codecs.Crc32cCodec(),
)
movie = zarr.open_array("movie.zarr")[:]
```

## NWB

For an HDF5 NWB file with an acquisition named `movie`, use `secondtake.nwb.compress("source.nwb", "small.nwb", "movie", ratio=20)` after `import secondtake.nwb`. Omit the ratio to keep every bit. PyNWB can open the result without a plugin. [The guide](docs/guide.md#nwb) shows how to restore the pixels and how to use NWB-Zarr.

## Limits

- **The guarantee holds for the median recording, not for each one.** Most of the 40 hold few cells.
- **It held under a stricter check.** The second recordings are simulated. A first run had their noise too strong on 17 of the 40, which made the rule too lenient there. The run repeated with corrected noise also met all ten conditions at 20 times, and a separate program reached the same verdict.
- Two-photon recordings alone and camera voltage recordings alone each miss one of the ten conditions, the cells that CaImAn finds again.
- At 40 times smaller three of the ten conditions fail.
- Weak cells lose height. In simulations a small cell with a peak of 0.7 times the pixel noise lost 13 to 15%.
- Both formats now check each packet with CRC-32C. Version 0.2 reads 0.1 files without this protection. Use `decode(data, shape=movie.shape)` to check the frame count too.
- Version 0.2 counts checksum bytes towards the requested ratio. This can change the lossy output. The benchmark has yet to be repeated for 0.2.

## Cite

Cite the [paper][paper] and this repository, [CITATION.cff](CITATION.cff) has both. The recordings, the rule and every table are in [CaVaBench](https://github.com/XHCFS/cavabench).

## Licence

The library and the package are under Apache-2.0, and the patches in [ffmpeg](ffmpeg/README.md) are under LGPL-2.1-or-later because FFmpeg asks for it.

[paper]: PAPER_URL
