# Changelog

A version 0.x may change the file formats. This file says when it does.

## 0.2.0, 29 December 2026

- `secondtake.nwb.compress` and `decompress` for HDF5 NWB acquisitions, with the movie in NWB scratch space. Restoring a lossy movie writes a note with the byte size of the store.
- CRC-32C checks on NBC3 frames and NBL1 blocks and groups, including the header in each check. A new header flag requires checksums on every packet, including embedded frames. Old streams still decode through `nbc_decoder_from_header` and `nbl_decoder_from_header`, while `nbc_decoder_new` and `nbl_decoder_new` now expect checksums. New streams need an updated reader.
- `nbc_decode` and `nbl_decode` still return -1 for any error. `nbc_decoder_last_error` and `nbl_decoder_last_error` report a missing or wrong checksum.
- Checksum bytes count towards the target size, so lossy samples can differ from 0.1.0. The published results are for 0.1.0.
- A ninth FFmpeg patch to write and verify the checksums in NBC3 and verify them in NBL1.

## 0.1.0, 28 December 2026

- `encode` and `decode`, exact (format NBC3) or to a chosen ratio (format NBL1)
- codecs for Zarr format 3 and for numcodecs, and NWB files through hdmf-zarr
- the C library and the command line program `nbc`, in the version that was run on the 40 test recordings
- FFmpeg patches that read both formats and write NBC3
