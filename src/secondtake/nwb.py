"""Store a movie in the scratch space of a PyNWB HDF5 file."""

import json

import h5py
import numpy as np
from pynwb import NWBHDF5IO
from pynwb.image import ImageSeries

from secondtake._nbc import check, decode, encode


def _series(nwb, name):
    series = nwb.acquisition.get(name)
    if not isinstance(series, ImageSeries) or series.external_file is not None:
        raise ValueError(f"need an ImageSeries with embedded data in acquisition/{name}")
    return series


def _export(io, nwb, series, target):
    series.set_modified()
    # export requires mode w in PyNWB
    # open exclusively first to protect the original
    with h5py.File(target, "x") as file, NWBHDF5IO(path=target, file=file, mode="w") as out:
        out.export(src_io=io, nwbfile=nwb, write_args={"link_data": False})


def compress(source, target, series, ratio=None):
    """Copy an NWB file to a new file, compressing one acquisition by name.

    The movie must fit in memory. Without a ratio every pixel is kept.
    """
    with NWBHDF5IO(source, mode="r") as io:
        nwb = io.read()
        image = _series(nwb, series)
        key = "secondtake_" + series
        if key in nwb.scratch or image.format == "secondtake":
            raise ValueError(f"already in use: {key}")
        data = image.data
        dtype = data.dtype.newbyteorder("=")
        check(data.shape, dtype)
        stream = encode(data.astype(dtype)[:], ratio)
        info = dict(
            codec=stream[:4].decode(), acquisition=series, shape=data.shape, dtype=dtype.name, format=image.format
        )
        nwb.add_scratch(np.frombuffer(stream, np.uint8), name=key, description=json.dumps(info))
        # keep one entry per timestamp without placeholder pixels
        image.fields["data"] = np.empty((len(data), 0, 0), data.dtype)
        image.fields["format"] = "secondtake"
        _export(io, nwb, image, target)


def decompress(source, target, series):
    """Copy an NWB file to a new file, restoring a compressed acquisition by name."""
    with NWBHDF5IO(source, mode="r") as io:
        nwb = io.read()
        image = _series(nwb, series)
        key = "secondtake_" + series
        if image.format != "secondtake" or key not in nwb.scratch:
            raise ValueError(f"no compressed movie for acquisition/{series}")
        scratch = nwb.scratch[key]
        info = json.loads(scratch.description)
        stream = scratch.data[:]
        if (
            info["acquisition"] != series or info["codec"].encode() != stream[:4].tobytes()
            or info["dtype"] != image.data.dtype.name or info["shape"][0] != len(image.data)
        ):
            raise ValueError(f"inconsistent metadata for acquisition/{series}")
        movie = decode(stream, info["shape"])
        if movie.dtype != image.data.dtype.newbyteorder("="):
            raise ValueError(f"wrong sample type for acquisition/{series}")
        image.fields["data"] = movie.astype(image.data.dtype, copy=False)
        image.fields["format"] = info["format"]
        if info["codec"] == "NBL1":
            note = f"Pixels were restored from a secondtake lossy store of {len(stream)} bytes."
            image.fields["comments"] = f"{image.comments}\n{note}" if image.comments else note
        nwb.scratch.pop(key)
        _export(io, nwb, image, target)
