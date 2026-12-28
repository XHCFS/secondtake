import numpy as np
from numcodecs.abc import Codec
from numcodecs.compat import ensure_contiguous_ndarray, ndarray_copy

from secondtake._nbc import decode, encode, plain_ratio


class Secondtake(Codec):
    """Compressor for numcodecs and Zarr format 2, each chunk is a movie of (frames, height, width).

    With a ratio every chunk is stored that many times smaller, see secondtake.encode.
    Then write whole chunks, a chunk that is filled bit by bit loses detail every time.
    """

    codec_id = "secondtake"

    def __init__(self, ratio=None):
        self.ratio = plain_ratio(ratio)

    def encode(self, buf):
        movie = np.asarray(buf)
        # Zarr reads a chunk back in the memory order it had, which the stream does not store
        if not movie.flags.c_contiguous:
            raise ValueError("chunk must be contiguous in C order")
        return encode(movie, self.ratio)

    def decode(self, buf, out=None):
        if out is not None and not np.asarray(out).flags.c_contiguous:
            raise ValueError("out must be contiguous in C order")
        return ndarray_copy(decode(ensure_contiguous_ndarray(buf).view(np.uint8)), out)
