# Changelog

A version 0.x may change the file formats. This file says when it does.

## 0.2.0, 29 December 2026

- `secondtake.nwb.compress` and `decompress` for HDF5 NWB acquisitions, with the movie in NWB scratch space

## 0.1.0, 28 December 2026

- `encode` and `decode`, exact (format NBC3) or to a chosen ratio (format NBL1)
- codecs for Zarr format 3 and for numcodecs, and NWB files through hdmf-zarr
- the C library and the command line program `nbc`, in the version that was run on the 40 test recordings
- FFmpeg patches that read both formats and write NBC3
