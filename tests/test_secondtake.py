from datetime import datetime, timezone
from pathlib import Path

import google_crc32c
import numcodecs
import numpy as np
import pytest
import zarr
from hdmf_zarr import NWBZarrIO, ZarrDataIO
from pynwb import NWBFile
from pynwb.image import ImageSeries

from secondtake import decode, encode
from secondtake.numcodecs import Secondtake
from secondtake.zarr import SecondtakeCodec


def make_movie(shape=(130, 24, 31), dtype=np.uint16):
    rng = np.random.default_rng(0)
    noise = rng.normal(0, 40, shape)
    noise[:, :, 1:] += noise[:, :, :-1] / 2
    offset = 0 if dtype == np.int16 else 1000
    return (offset + rng.uniform(0, 300, shape[1:]) + noise).astype(dtype)


def assert_same(a, b):
    assert a.dtype == b.dtype
    np.testing.assert_array_equal(a, b)


@pytest.mark.parametrize("dtype", [np.uint16, np.int16])
@pytest.mark.parametrize("shape", [(130, 24, 31), (1, 1, 1), (0, 4, 5), (12, 1, 70000), (40, 9, 1)])
def test_round_trip(shape, dtype):
    movie = make_movie(shape, dtype)
    assert_same(decode(encode(movie)), movie)


@pytest.mark.parametrize("dtype", [np.uint16, np.int16])
def test_full_range(dtype):
    info = np.iinfo(dtype)
    movie = np.random.default_rng(1).integers(info.min, info.max, (20, 16, 16), dtype, endpoint=True)
    movie[3], movie[4] = info.min, info.max
    assert_same(decode(encode(movie)), movie)


@pytest.mark.parametrize("dtype", [np.uint16, np.int16])
@pytest.mark.parametrize("shape", [(130, 24, 31), (43, 40, 50), (16, 64, 64)])
def test_lossy(shape, dtype):
    movie = make_movie(shape, dtype)
    data = encode(movie, 6)
    assert data[:4] == b"NBL1" and len(data) * 6 <= movie.nbytes
    back = decode(data)
    assert back.shape == shape and back.dtype == dtype
    assert not np.array_equal(back, movie)
    assert np.diff(back.astype(float), axis=0).std() == pytest.approx(np.diff(movie.astype(float), axis=0).std(), rel=0.05)
    np.testing.assert_allclose(back.mean(0), movie.mean(0), atol=40)


def test_lossy_blocks():
    # 256 MB hold 131072 of these frames, so this is one long block and a shorter one
    movie = make_movie((200000, 1, 3))
    data = encode(movie, 3)
    assert data[:4] == b"NBL1" and len(data) * 3 <= movie.nbytes
    assert decode(data).shape == movie.shape


def test_lossless_when_that_is_small_enough():
    movie = np.repeat(make_movie((1, 40, 40)), 200, axis=0)
    data = encode(movie, 20)
    assert data == encode(movie) and len(data) * 20 <= movie.nbytes


@pytest.mark.parametrize("shape, ratio", [((15, 24, 31), 5), ((130, 24, 31), 10000), ((0, 4, 5), 20)])
def test_lossless_when_it_cannot_be_that_small(shape, ratio):
    movie = make_movie(shape)
    assert encode(movie, ratio) == encode(movie)


def test_lossless_as_long_as_it_can_be():
    movie = make_movie((40, 64, 64))
    best = movie.nbytes / len(encode(movie))
    assert encode(movie, best) == encode(movie)
    assert encode(movie, best + 0.001)[:4] == b"NBL1"


@pytest.mark.parametrize("use", [lambda ratio: encode(make_movie(), ratio), Secondtake, SecondtakeCodec])
@pytest.mark.parametrize("ratio", [0, 0.5, -20, np.nan, np.inf])
def test_ratio_refused(use, ratio):
    with pytest.raises(ValueError, match="ratio"):
        use(ratio)


@pytest.mark.parametrize("ratio", [None, 6])
def test_strided_input(ratio):
    part = make_movie()[::2, ::-1, 1::3]
    assert encode(part, ratio) == encode(part.copy(), ratio)
    assert_same(decode(encode(part)), part)


def test_example_of_format_md():
    movie = np.array([[[100, 101, 99], [102, 100, 98]], [[101, 100, 99], [100, 103, 97]]], np.uint16)
    old = bytes.fromhex("4e42433300000000 0200000003000000 07 01 88141c128701 0b 00 98fb6708a503b80fe890")
    assert_same(decode(old), movie)
    assert encode(movie) == bytes.fromhex(
        "4e42433302000000 0200000003000000 0b c1 88141c128701 c0dc9667 0f c0 98fb6708a503b80fe890 d7c0654f"
    )


def test_legacy_files():
    # both legacy files decode to the same samples
    samples = Path(__file__).parent.parent / "ffmpeg/fate-suite/nbc"
    lossless = (samples / "lossless.nbc").read_bytes()
    lossy = (samples / "escape.nbl").read_bytes()
    assert lossless[4:8] == b"\0\0\0\0" and lossy[4:8] == b"\0\0\0\0"
    movie = decode(lossless)
    assert movie.shape == (203, 2, 3)
    assert_same(decode(lossy), movie)


@pytest.mark.parametrize(
    "movie",
    [
        np.zeros((4, 4), np.uint16),
        np.zeros((2, 4, 4), np.float32),
        np.zeros((2, 4, 4), np.dtype(np.uint16).newbyteorder()),
        np.zeros((2, 0, 4), np.uint16),
        np.zeros((1, 4097, 4096), np.uint16),
    ],
)
def test_encode_refuses(movie):
    with pytest.raises(ValueError):
        encode(movie)


@pytest.mark.parametrize("ratio", [None, 5])
def test_decode_refuses(ratio):
    data = encode(make_movie((40, 32, 32)), ratio)
    for bad in (b"", data[:15], b"X" + data[1:], data[:-1], data + b"\x80", data + b"\x00", data + b"\xff" * 5):
        with pytest.raises(ValueError):
            decode(bad)


def test_decode_refuses_another_shape():
    movie = make_movie((40, 32, 32))
    for ratio in (None, 5):
        data = encode(movie, ratio)
        assert decode(data, movie.shape).shape == movie.shape
        for shape in ((40, 32, 31), (40, 16, 64), (39, 32, 32), (8, 32, 32), (0, 32, 32), (41, 32, 32), (400, 32, 32)):
            with pytest.raises(ValueError, match="frames"):
                decode(data, shape)


@pytest.mark.parametrize("ratio", [None, 2])
def test_damaged_frame_size(ratio):
    data = encode(np.repeat(make_movie((1, 1, 1)), 100000, axis=0) if ratio is None else make_movie((99, 32, 32)), ratio)
    assert data[:4] == (b"NBL1" if ratio else b"NBC3")
    for at in range(8, 16):
        for bit in range(8):
            bad = bytearray(data)
            bad[at] ^= 1 << bit
            with pytest.raises(ValueError):
                decode(bad)


def packets(data):
    """Every packet with its size in front."""
    at, out = 16, []
    while at < len(data):
        size = shift = 0
        start = at
        while True:
            byte = data[at]
            size |= (byte & 127) << shift
            at, shift = at + 1, shift + 7
            if byte < 128:
                break
        at += size
        out.append(data[start:at])
    return out


def test_lossy_refuses_missing_packets():
    data = encode(make_movie((40, 32, 32)), 5)
    block, *groups = packets(data)
    assert len(groups) == 5
    for bad in ([block, *groups[:4]], [block], groups, [block, block, *groups], [block, *groups, groups[4]]):
        with pytest.raises(ValueError):
            decode(data[:16] + b"".join(bad))
    assert decode(data[:16]).shape == (0, 32, 32)


@pytest.mark.parametrize("shape, ratio, times", [((12, 8, 8), None, 2000), ((24, 32, 32), 4, 200)])
def test_damage_never_crashes(shape, ratio, times):
    data = encode(make_movie(shape), ratio)
    rng = np.random.default_rng(2)
    refused = 0
    for _ in range(times):
        bad = bytearray(data)
        bad[rng.integers(16, len(data))] ^= 1 << rng.integers(8)
        try:
            decode(bad)
        except ValueError:
            refused += 1
    assert refused == times


@pytest.mark.parametrize("ratio", [None, 5])
def test_packet_checksums(ratio):
    data = encode(make_movie((40, 32, 32)), ratio)
    assert data[:4] == (b"NBL1" if ratio else b"NBC3")
    assert data[4:8] == b"\x02\0\0\0"
    offsets = [4]
    at = 16
    for part in packets(data):
        flags = at + next(i for i, byte in enumerate(part) if byte < 128) + 1
        assert data[flags] & 0xc0 == 0xc0
        bad = bytearray(data)
        bad[flags] ^= 0xc0
        with pytest.raises(ValueError, match="checksum"):
            decode(bad)
        offsets.extend((at + len(part) // 2, at + len(part) - 1))
        at += len(part)
    for offset in offsets:
        bad = bytearray(data)
        bad[offset] ^= 1 if offset == 4 else 0xff
        with pytest.raises(ValueError, match="checksum"):
            decode(bad)


def test_embedded_frames_require_checksums():
    data = (Path(__file__).parent.parent / "ffmpeg/fate-suite/nbc/escape.nbl").read_bytes()
    header = data[:4] + b"\x02" + data[5:16]
    block = bytearray(packets(data)[0])
    # wrap the legacy movies in a marked block with a valid outer checksum
    assert block[:3] == b"\xd0\x02\x01"
    block[0] += 4
    block[2] |= 0xc0
    crc = google_crc32c.value(header + block[2:])
    with pytest.raises(ValueError, match="checksum"):
        decode(header + block + crc.to_bytes(4, "little"))


def test_numcodecs():
    movie = make_movie()
    codec = numcodecs.get_codec({"id": "secondtake", "ratio": 6})
    assert codec == Secondtake(ratio=6) and codec.get_config() == {"id": "secondtake", "ratio": 6}
    data = codec.encode(movie)
    assert data == encode(movie, 6)
    # the decoder does not need to know the ratio
    assert_same(Secondtake().decode(data), decode(data))
    codec = numcodecs.get_codec({"id": "secondtake"})
    assert codec == Secondtake()
    data = codec.encode(movie)
    assert_same(codec.decode(data), movie)
    out = np.empty_like(movie)
    codec.decode(data, out)
    assert_same(out, movie)
    with pytest.raises(ValueError, match="C order"):
        codec.encode(np.asfortranarray(movie))
    with pytest.raises(ValueError, match="C order"):
        codec.decode(data, np.asfortranarray(movie))


@pytest.mark.parametrize(
    "settings",
    [
        {"serializer": SecondtakeCodec(ratio=np.int64(6)), "compressors": None},
        {"zarr_format": 2, "compressors": Secondtake(ratio=np.float32(6))},
    ],
)
def test_zarr_lossy(tmp_path, settings):
    movie = make_movie((130, 24, 40))
    zarr.create_array(tmp_path / "m", data=movie, chunks=(65, 24, 40), **settings)
    array = zarr.open_array(tmp_path / "m", mode="r")
    assert "'ratio': 6" in str(array.metadata.to_dict())
    for t in (0, 65):
        assert_same(array[t : t + 65], decode(encode(movie[t : t + 65], 6)))


@pytest.mark.parametrize("dtype", [np.uint16, np.int16])
@pytest.mark.parametrize(
    "settings",
    [
        {"serializer": SecondtakeCodec(), "compressors": None},
        {"serializer": SecondtakeCodec(), "compressors": None, "config": {"order": "F"}},
        {"zarr_format": 2, "compressors": Secondtake()},
    ],
)
def test_zarr(tmp_path, settings, dtype):
    movie = make_movie(dtype=dtype)
    array = zarr.create_array(tmp_path / "m", shape=movie.shape, dtype=dtype, chunks=(50, 24, 20), **settings)
    array[:] = movie
    array = zarr.open_array(tmp_path / "m", mode="r")
    assert "secondtake" in str(array.metadata.to_dict())
    assert_same(array[:], movie)
    assert_same(array[45:55, 3, 15:25], movie[45:55, 3, 15:25])


def test_zarr_big_endian_movie(tmp_path):
    movie = make_movie()
    array = zarr.create_array(
        tmp_path / "m", shape=movie.shape, dtype=np.uint16, chunks=(65, 24, 31), serializer=SecondtakeCodec(), compressors=None
    )
    array[:] = movie.astype(">u2")
    assert_same(array[:], movie)


def test_zarr_time_last(tmp_path):
    movie = make_movie().transpose(1, 2, 0)
    turn = zarr.codecs.TransposeCodec(order=(2, 0, 1))
    array = zarr.create_array(tmp_path / "m", data=movie, chunks=(24, 31, 65), filters=turn, serializer=SecondtakeCodec())
    assert_same(array[:], movie)


@pytest.mark.parametrize("compressors", [None, zarr.codecs.Crc32cCodec()])
def test_zarr_checksum_finds_damage(tmp_path, compressors):
    movie = make_movie()
    zarr.create_array(
        tmp_path / "m",
        data=movie,
        chunks=movie.shape,
        serializer=SecondtakeCodec(),
        compressors=compressors,
    )
    assert_same(zarr.open_array(tmp_path / "m")[:], movie)
    chunk = tmp_path / "m/c/0/0/0"
    data = bytearray(chunk.read_bytes())
    data[30] ^= 1
    chunk.write_bytes(data)
    with pytest.raises(ValueError, match="[Cc]hecksum"):
        zarr.open_array(tmp_path / "m")[:]


def test_zarr_refuses(tmp_path):
    for shape, dtype in (((8, 8), np.uint16), ((8, 8, 8), np.float32)):
        with pytest.raises(ValueError, match="need"):
            zarr.create_array(tmp_path / "m", shape=shape, dtype=dtype, serializer=SecondtakeCodec())


def test_zarr_refuses_chunk_of_another_array(tmp_path):
    zarr.create_array(tmp_path / "m", data=make_movie(), chunks=(130, 24, 31), serializer=SecondtakeCodec(), compressors=None)
    (tmp_path / "m/c/0/0/0").write_bytes(encode(make_movie((130, 31, 24))))
    with pytest.raises(ValueError, match="frames are"):
        zarr.open_array(tmp_path / "m")[:]
    (tmp_path / "m/c/0/0/0").write_bytes(encode(make_movie(dtype=np.int16)))
    with pytest.raises(ValueError, match="chunk holds"):
        zarr.open_array(tmp_path / "m")[:]


@pytest.mark.parametrize("ratio", [None, 6])
@pytest.mark.parametrize("dtype", [np.uint16, np.int16])
def test_nwb(tmp_path, dtype, ratio):
    movie = make_movie(dtype=dtype)
    nwb = NWBFile(
        session_description="test",
        identifier="test",
        session_start_time=datetime(2026, 1, 1, tzinfo=timezone.utc),
    )
    data = ZarrDataIO(movie, chunks=(65, 24, 31), serializer=SecondtakeCodec(ratio), compressors=False)
    nwb.add_acquisition(ImageSeries(name="movie", data=data, unit="n.a.", rate=30.0))
    with NWBZarrIO(tmp_path / "m.nwb.zarr", mode="w") as io:
        io.write(nwb)
    with NWBZarrIO(tmp_path / "m.nwb.zarr", mode="r") as io:
        stored = io.read().acquisition["movie"].data
        assert stored.serializer == SecondtakeCodec(ratio)
        parts = [decode(encode(movie[t : t + 65], ratio)) for t in (0, 65)]
        assert_same(stored[:], np.concatenate(parts))
        assert ratio or np.array_equal(stored[:], movie)
