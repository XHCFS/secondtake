import json
from datetime import datetime, timezone

import h5py
import numpy as np
import pytest
from pynwb import NWBFile, NWBHDF5IO, TimeSeries, validate
from pynwb.image import ImageSeries
from pynwb.ophys import OnePhotonSeries, OpticalChannel, TwoPhotonSeries

from secondtake import decode, encode
from secondtake.nwb import compress, decompress


def write_movie(path, kind, movie):
    nwb = NWBFile("test", "example", datetime(2026, 1, 1, tzinfo=timezone.utc))
    args = {"comments": "Original recording"}
    if kind is not ImageSeries:
        args["imaging_plane"] = nwb.create_imaging_plane(
            name="plane", optical_channel=OpticalChannel(name="green", description="test", emission_lambda=510.0),
            description="test", device=nwb.create_device(name="scope"), excitation_lambda=920.0,
            indicator="GCaMP", location="V1",
        )
    if kind is TwoPhotonSeries:
        args.update(timestamps=np.arange(len(movie)) / 30, format="raw")
    else:
        args.update(rate=30.0)
    nwb.add_acquisition(kind(name="movie", data=movie, unit="counts", conversion=2.0, **args))
    nwb.add_acquisition(TimeSeries(name="other", data=np.arange(4), unit="V", rate=2.0))
    nwb.add_scratch(np.arange(3), name="keep", description="another dataset")
    with NWBHDF5IO(path, mode="w") as io:
        io.write(nwb)


@pytest.mark.parametrize("kind", [ImageSeries, OnePhotonSeries, TwoPhotonSeries])
@pytest.mark.parametrize("ratio,dtype", [(None, ">i2"), (6, "<u2")])
def test_nwb_hdf5(tmp_path, kind, ratio, dtype):
    source, packed, back = (tmp_path / name for name in ("source.nwb", "packed.nwb", "back.nwb"))
    movie = np.random.default_rng(42).integers(0, 1024, (40, 32, 32), np.uint16)
    if ratio is None:
        movie = movie.astype(np.int16) - 512
    write_movie(source, kind, movie.astype(dtype))
    with h5py.File(source, "r") as file:
        dtype = file["acquisition/movie/data"].dtype
    compress(source, packed, "movie", ratio)
    source.unlink()
    with NWBHDF5IO(packed, mode="r") as io:
        assert validate(io=io) == []
        nwb = io.read()
        image = nwb.acquisition["movie"]
        assert image.data.shape == (len(movie), 0, 0)
        assert image.format == "secondtake"
        scratch = nwb.scratch["secondtake_movie"]
        assert scratch.data.dtype == np.uint8
        assert json.loads(scratch.description)["codec"] == ("NBL1" if ratio else "NBC3")
        assert scratch.data[:].tobytes() == encode(movie, ratio)
        store_size = scratch.data.size
    decompress(packed, back, "movie")
    packed.unlink()
    with NWBHDF5IO(back, mode="r") as io:
        assert validate(io=io) == []
        nwb = io.read()
        assert nwb.identifier == "example"
        np.testing.assert_array_equal(nwb.acquisition["other"].data[:], np.arange(4))
        np.testing.assert_array_equal(nwb.scratch["keep"].data[:], np.arange(3))
        assert "secondtake_movie" not in nwb.scratch
        image = nwb.acquisition["movie"]
        expected = "Original recording"
        if ratio is not None:
            expected += f"\nPixels were restored from a secondtake lossy store of {store_size} bytes."
        assert image.comments == expected
        assert type(image) is kind and image.unit == "counts" and image.conversion == 2
        if kind is TwoPhotonSeries:
            np.testing.assert_array_equal(image.timestamps[:], np.arange(len(movie)) / 30)
            assert image.format == "raw"
        else:
            assert image.rate == 30 and image.format is None
        if kind is not ImageSeries:
            assert image.imaging_plane.device.name == "scope"
        assert image.data.dtype == np.dtype(dtype)
        np.testing.assert_array_equal(image.data[:], decode(encode(movie, ratio)) if ratio else movie)


def test_nwb_errors(tmp_path):
    source = tmp_path / "source.nwb"
    packed = tmp_path / "packed.nwb"
    write_movie(source, ImageSeries, np.ones((3, 5, 6), np.int16))
    with pytest.raises(OSError):
        compress(source, source, "movie")
    for name in ("other", "absent"):
        with pytest.raises(ValueError, match="ImageSeries"):
            compress(source, packed, name)
    with pytest.raises(ValueError, match="no compressed movie"):
        decompress(source, packed, "movie")
    compress(source, packed, "movie")
    with pytest.raises(ValueError, match="already in use"):
        compress(packed, tmp_path / "again.nwb", "movie")
    with h5py.File(packed, "r+") as file:
        file["scratch/secondtake_movie"][-1] ^= 1
    with pytest.raises(ValueError, match="checksum"):
        decompress(packed, tmp_path / "back.nwb", "movie")
    with h5py.File(packed, "r+") as file:
        file["scratch/secondtake_movie"][0] = 0
    with pytest.raises(ValueError, match="metadata"):
        decompress(packed, tmp_path / "back.nwb", "movie")
