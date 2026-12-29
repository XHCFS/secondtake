# API

## secondtake

### `encode(movie, ratio=None)`

Compresses a movie and returns the content of an `.nbc` or `.nbl` file as `bytes`.

- `movie`: array of `int16` or `uint16` in native byte order, with the shape (frames, height, width) and at most 2^24 pixels in a frame.
- `ratio`: `None` keeps every pixel. A number from 1 makes the result at least that many times smaller than the array, with loss unless it can be that small without. A movie that cannot be made that small is stored without loss and is larger.

Raises `ValueError` for another shape, type or ratio, and `MemoryError`. The result starts with `b"NBC3"` when nothing was lost and with `b"NBL1"` otherwise.

### `decode(data, shape=None)`

Returns the movie that `encode` stored, as an array of the same type and shape.

- `data`: `bytes` or any buffer of bytes.
- `shape`: when given, a movie of another shape is refused before it takes much memory.

Raises `ValueError` on a checksum mismatch or other detected damage. Since 0.2.0 both formats store CRC-32C per packet. Legacy packets have no checksum and may decode incorrectly after damage. Supply `shape` to catch a changed frame count.

## secondtake.nwb

### `compress(source, target, series, ratio=None)`

Writes a new HDF5 NWB file with the named acquisition stored in [scratch space](guide.md#hdf5). The acquisition must be an embedded `ImageSeries`, `OnePhotonSeries` or `TwoPhotonSeries` with 3D 16-bit integer data. The movie must fit in memory. The ratio works as in `encode`.

### `decompress(source, target, series)`

Writes a new HDF5 NWB file with the named acquisition restored. Both functions take file paths and an acquisition name, require a target that does not exist and return `None`. After a lossy restore the comments of the acquisition say that the pixels were restored from a lossy store of that many bytes.

## secondtake.zarr

### `SecondtakeCodec(ratio=None)`

Serializer for Zarr format 3. Each chunk is a movie of (frames, height, width), stored as by `encode`. The name in the metadata is `secondtake`.

## secondtake.numcodecs

### `Secondtake(ratio=None)`

Compressor for Zarr format 2 and other users of numcodecs, with the id `secondtake`. Chunks have to be contiguous in C order.

## C

[`nbc.h`](https://github.com/XHCFS/secondtake/blob/main/codec/nbc.h) and [`nbl.h`](https://github.com/XHCFS/secondtake/blob/main/codec/nbl.h) describe every function. `nbc_decode` and `nbl_decode` return `-1` on any error. After a failure, `nbc_decoder_last_error` and `nbl_decoder_last_error` say whether it was a checksum mismatch.
