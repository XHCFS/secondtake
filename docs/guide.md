# Guide

## Movies

A movie is an array of `int16` or `uint16` in the byte order of the machine, with the shape (frames, height, width). A frame has at most 2^24 pixels. Store raw recordings, before motion correction or denoising. The lossy mode was only tested on those.

`encode(movie, ratio=20)` gives a file that is at least 20 times smaller than the array. There are two exceptions:

- A movie that is that small without loss is stored without loss.
- A movie that cannot be made that small, such as one of less than 16 frames, is stored without loss and is larger than you asked for.

`data[:4]` is `b"NBC3"` when nothing was lost and `b"NBL1"` otherwise.

The movie has to fit in memory. The [command line program](#command-line) reads from the file and needs about 120 MB for 1000 frames of 512 by 512 pixels.

## Zarr

```python
import numpy as np
import zarr
from secondtake.zarr import SecondtakeCodec

movie = np.load("movie.npy")
zarr.create_array(
    "movie.zarr",
    data=movie,
    chunks=(1000, *movie.shape[1:]),
    serializer=SecondtakeCodec(ratio=20),
    compressors=zarr.codecs.Crc32cCodec(),
)
movie = zarr.open_array("movie.zarr")[:]
```

Whoever reads the file needs the package installed, but does not import it. `SecondtakeCodec()` keeps every bit. The codec reads chunks of both kinds, whatever its ratio.

- **Use chunks of 1000 frames or more with a ratio.** Shorter ones have the same size and lose more. Without a ratio 250 frames are enough.
- **Write whole chunks.** When a chunk is filled bit by bit, Zarr decodes and codes it again every time and the loss adds up.
- **Keep whole frames in a chunk** as above.
- `Crc32cCodec` adds a checksum of 4 bytes to each chunk. The formats have none.
- Zarr fills up the last chunk, and the filled frames count towards the ratio. A last chunk with few frames of its own is stored less than 20 times smaller.
- Chunks are coded side by side in memory. When there is not enough of it, `zarr.config.set({"async.concurrency": 1})` codes one after the other.
- A movie with time as its last axis needs `filters=zarr.codecs.TransposeCodec(order=(2, 0, 1))`.
- Every chunk, and every movie stored by a separate call, rounds with its own random offsets. The noise of trials stored apart averages out as in the originals.

For Zarr format 2 and other users of numcodecs the compressor is `secondtake.numcodecs.Secondtake(ratio=20)`.

## NWB

```python
from datetime import datetime, timezone

from hdmf_zarr import NWBZarrIO, ZarrDataIO
from pynwb import NWBFile
from pynwb.image import ImageSeries

data = ZarrDataIO(
    movie,
    chunks=(1000, *movie.shape[1:]),
    serializer=SecondtakeCodec(ratio=20),
    compressors=zarr.codecs.Crc32cCodec(),
)
nwb = NWBFile("one cell", "example", datetime(2026, 1, 1, tzinfo=timezone.utc))
nwb.add_acquisition(ImageSeries(name="movie", data=data, unit="n.a.", rate=30.0))
with NWBZarrIO("movie.nwb.zarr", mode="w") as io:
    io.write(nwb)
```

`TwoPhotonSeries` takes `data` in the same way. NWB files in HDF5 are not supported.

## Command line

The program `nbc` is one C program without dependencies.

```sh
git clone https://github.com/XHCFS/secondtake
make -C secondtake/codec
secondtake/codec/nbc movie.npy movie.nbc       # keeps every bit
secondtake/codec/nbc movie.npy movie.nbl 20    # 20 times smaller
secondtake/codec/nbc -d movie.nbl back.npy     # reads both
```

It writes the same bytes as the package. Very close to the ratio that the exact mode reaches, the two can choose different modes.

## C

Copy `nbc.c`, `nbl.c` and their headers from `codec` into your project, and build with `-ffp-contract=off` and without `-ffast-math`, so that every machine decodes the same lossy movie. `nbc.h` is the exact mode and `nbl.h` the lossy one, and each function is described there. Frames are coded one by one in the exact mode and in blocks of 256 MB of samples, or 256 frames when that is more, in the lossy one.

## FFmpeg

The patches in [ffmpeg](https://github.com/XHCFS/secondtake/tree/main/ffmpeg) let FFmpeg read both formats and write the exact one. Its README says how to apply them.
