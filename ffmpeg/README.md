# FFmpeg patches

Nine patches that teach FFmpeg both formats of secondtake. They read NBC3 (exact) and NBL1 (lossy) from `.nbc` and `.nbl` files and write NBC3 into Matroska, NUT and AVI. There is no encoder for NBL1, use the package or `nbc`. The patches are not part of FFmpeg yet.

Apply all nine for secondtake 0.2.0. The last patch adds CRC-32C to the NBC3 encoder and checks it in both decoders. Both decoders require checksums when the stream header marks them as mandatory, including on frames inside NBL1 blocks. They still read unmarked 0.1 files. Use `-xerror` to stop FFmpeg at the first decoding error.

They are made for FFmpeg at commit [4bb3912](https://github.com/FFmpeg/FFmpeg/commit/4bb39122545d627f11db62ff3fb503c1d27218aa) of 23 December 2026.

```sh
git clone https://github.com/XHCFS/secondtake
git clone https://github.com/FFmpeg/FFmpeg && cd FFmpeg
git checkout 4bb3912
git am ../secondtake/ffmpeg/*.patch
./configure && make
```

Read a file, and store a recording of raw 16-bit samples without loss:

```sh
./ffmpeg -i movie.nbl -f rawvideo movie.raw
./ffmpeg -f rawvideo -pixel_format gray16le -video_size 512x512 -framerate 30 -i movie.raw -c:v nbc3 movie.mkv
```

- Signed recordings need `-signed 1` before the output name. They are stored without loss either way, but larger without it.
- FFmpeg has no signed grey format, so signed samples come out as `gray16le` with their bits unchanged.
- Only the first frame is a key frame unless `-g N` is given. Seeking needs more of them.

The tests are `make fate-nbc3 fate-nbl1 SAMPLES=DIR`, where `DIR` is a copy of `fate-suite`.

The patches are under LGPL-2.1-or-later, see [COPYING.LGPLv2.1](COPYING.LGPLv2.1), because they become part of FFmpeg's libraries.
