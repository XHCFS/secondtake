# Guide

## Movies

A movie is an array of `int16` or `uint16` in the byte order of the machine, with the shape (frames, height, width). A frame has at most 2^24 pixels. The lossy tests included motion-corrected and registered series: the Allen tuning movie is MotionCorrectedTwoPhotonSeries, and the ten GENIE test movies are Registered movie 0.

`encode(movie, ratio=20)` gives a file that is at least 20 times smaller than the array. There are two exceptions:

- A movie that is that small without loss is stored without loss.
- A movie that cannot be made that small, such as one of less than 16 frames, is stored without loss and is larger than you asked for.

`data[:4]` is `b"NBC3"` when nothing was lost and `b"NBL1"` otherwise.

Both modes write a CRC-32C checksum per packet. `decode` reads older files without a checksum and raises `ValueError` on a checksum mismatch. The check does not detect every missing or reordered packet. Pass the original shape to `decode` when you know it. Update readers to 0.2 or newer before writing new files.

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
- `Crc32cCodec` adds an optional checksum of the whole chunk, including packet sizes and order. Both formats already check individual packets.
- Zarr fills up the last chunk, and the filled frames count towards the ratio. A last chunk with few frames of its own is stored less than 20 times smaller.
- Chunks are coded side by side in memory. When there is not enough of it, `zarr.config.set({"async.concurrency": 1})` codes one after the other.
- A movie with time as its last axis needs `filters=zarr.codecs.TransposeCodec(order=(2, 0, 1))`.
- Every chunk, and every movie stored by a separate call, rounds with its own random offsets. The noise of trials stored apart averages out as in the originals.

For Zarr format 2 and other users of numcodecs the compressor is `secondtake.numcodecs.Secondtake(ratio=20)`.

## NWB

### HDF5

For an existing HDF5 file, start at `compress` below and use the name of the acquisition in your file. Here is a small example from scratch.

```python
from datetime import datetime, timezone

from pynwb import NWBFile, NWBHDF5IO
from pynwb.image import ImageSeries
from secondtake.nwb import compress, decompress

nwb = NWBFile("one cell", "example", datetime(2026, 1, 1, tzinfo=timezone.utc))
nwb.add_acquisition(ImageSeries(name="movie", data=movie, unit="counts", rate=30.0))
with NWBHDF5IO("source.nwb", mode="w") as io:
    io.write(nwb)

compress("source.nwb", "packed.nwb", "movie")
decompress("packed.nwb", "back.nwb", "movie")
with NWBHDF5IO("back.nwb", mode="r") as io:
    assert np.array_equal(io.read().acquisition["movie"].data[:], movie)
```

Add `ratio=20` to `compress` for a smaller copy with loss. The ratio applies to the movie alone. Both calls write a new file and leave the input alone. They handle an embedded `TwoPhotonSeries`, `OnePhotonSeries` or `ImageSeries` that fits in memory.

You can open the packed file in PyNWB or HDF5 without secondtake. The acquisition keeps the timing, unit and imaging plane. Its `format` is `secondtake` and its data have shape (frames, 0, 0). The pixels are stored once, as a one-dimensional array of bytes at `/scratch/secondtake_movie`, where `movie` is the acquisition name. The scratch description (the HDF5 `notes` attribute) is JSON giving the codec, acquisition name, shape, dtype and original format.

```python
with NWBHDF5IO("packed.nwb", mode="r") as io:
    stored = io.read().scratch["secondtake_movie"]
    print(stored.description)
    stream = stored.data[:].tobytes()
```

These are the bytes of an `.nbc` or `.nbl` file. Use `secondtake.decode(stream)` for the array alone, or `decompress` to put the pixels back in the acquisition and remove that scratch entry. After a lossy restore the comments of the acquisition say that the pixels were restored from a lossy store of that many bytes.

### NWB-Zarr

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

`TwoPhotonSeries` takes `data` in the same way. So does `OnePhotonSeries`.

## Command line

The program `nbc` is one C program without dependencies.

```sh
git clone https://github.com/XHCFS/secondtake
make -C secondtake/codec
secondtake/codec/nbc movie.npy movie.nbc       # keeps every bit
secondtake/codec/nbc movie.npy movie.nbl 20    # 20 times smaller
secondtake/codec/nbc -d movie.nbl back.npy     # reads both
```

On a checksum error it reports the number of good frames, leaves them in the output and exits with an error. It writes the same bytes as the package. Very close to the ratio that the exact mode reaches, the two can choose different modes.

## C

Copy `nbc.c`, `nbl.c` and their headers from `codec` into your project, and build with `-ffp-contract=off` and without `-ffast-math`, so that every machine decodes the same lossy movie. `nbc.h` is the exact mode and `nbl.h` the lossy one, and each function is described there. Frames are coded one by one in the exact mode and in blocks of 256 MB of samples, or 256 frames when that is more, in the lossy one.

Pass the 16-byte stream header to `nbc_decoder_from_header` or `nbl_decoder_from_header` to read either version. The constructors `nbc_decoder_new` and `nbl_decoder_new` expect checksums. Both decode functions return `-1` on any error. For a missing or incorrect checksum, `nbc_decoder_last_error` returns `NBC_BAD_CRC` and `nbl_decoder_last_error` returns `NBL_BAD_CRC`.

## FFmpeg

The patches in [ffmpeg](https://github.com/XHCFS/secondtake/tree/main/ffmpeg) let FFmpeg read both formats and write the exact one. Its README says how to apply them.
