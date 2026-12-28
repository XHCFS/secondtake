import asyncio
from dataclasses import dataclass

from zarr.abc.codec import ArrayBytesCodec

from secondtake._nbc import check, decode, encode, plain_ratio


@dataclass(frozen=True)
class SecondtakeCodec(ArrayBytesCodec):
    """Serializer for Zarr format 3, each chunk is a movie of (frames, height, width).

    With a ratio every chunk is stored that many times smaller, see secondtake.encode.
    Then write whole chunks, a chunk that is filled bit by bit loses detail every time.
    """

    ratio: float | None = None
    is_fixed_size = False

    def __post_init__(self):
        object.__setattr__(self, "ratio", plain_ratio(self.ratio))

    @classmethod
    def from_dict(cls, data):
        return cls(**data.get("configuration", {}))

    def to_dict(self):
        return {"name": "secondtake", "configuration": {"ratio": self.ratio}}

    def evolve_from_array_spec(self, array_spec):
        # validate() would see the dtype from before the filters
        check(array_spec.shape, array_spec.dtype.to_native_dtype())
        return self

    def compute_encoded_size(self, input_byte_length, chunk_spec):
        raise NotImplementedError

    async def _encode_single(self, chunk_data, chunk_spec):
        # Zarr passes a whole chunk on in the byte order it was given
        movie = chunk_data.as_numpy_array().astype(chunk_spec.dtype.to_native_dtype(), copy=False)
        data = await asyncio.to_thread(encode, movie, self.ratio)
        return chunk_spec.prototype.buffer.from_bytes(data)

    async def _decode_single(self, chunk_data, chunk_spec):
        movie = await asyncio.to_thread(decode, chunk_data.as_numpy_array(), chunk_spec.shape)
        dtype = chunk_spec.dtype.to_native_dtype()
        if movie.dtype != dtype:
            raise ValueError(f"chunk holds {movie.dtype}, not {dtype}")
        return chunk_spec.prototype.nd_buffer.from_numpy_array(movie)
