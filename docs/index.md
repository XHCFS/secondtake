# Getting started

secondtake stores calcium and voltage imaging movies in two ways. The exact mode keeps every bit in about half the size. With `ratio=20` the file is 20 times smaller than raw, and in tests of version 0.1.0 on noisier copies (A1) of the recordings, Suite2p and CaImAn typically found the decoded movie no further from A1 than a second recording of the same activity. [The fair rule](fair-rule.md) explains what that means, and [Results](results.md) what was measured and where it fails.

## Install

```sh
pip install git+https://github.com/XHCFS/secondtake
```

You need Python 3.12 or newer and gcc or clang, on Linux or macOS. For Zarr and NWB files:

```sh
pip install "secondtake[nwb] @ git+https://github.com/XHCFS/secondtake"
```

## A movie to try

Skip this when you have a recording as a `.npy` file. It makes one cell that blinks on a noisy background.

```python
import numpy as np

rng = np.random.default_rng(0)
y, x = np.mgrid[:64, :64]
cell = np.exp(-((y - 32) ** 2 + (x - 32) ** 2) / 20)
activity = np.convolve(rng.random(1000) < 0.01, np.exp(-np.arange(100) / 20))[:1000]
clean = 300 + 300 * activity[:, None, None] * cell
np.save("movie.npy", rng.normal(clean, np.sqrt(12 * clean)).astype(np.uint16))
```

## Store it and read it back

```python
import secondtake

movie = np.load("movie.npy")

exact = secondtake.encode(movie)
assert np.array_equal(secondtake.decode(exact), movie)

small = secondtake.encode(movie, ratio=20)
back = secondtake.decode(small)
print(f"exact {movie.nbytes / len(exact):.1f} times smaller, lossy {movie.nbytes / len(small):.1f} times")
```

Write `small` to a file and it is an `.nbl` file, the same bytes that the [command line program](guide.md#command-line) writes. `exact` is an `.nbc` file.

## Try it on your own data first

Take a recording you know well, store it at 20 times, and run your analysis on both. Compare the difference with the one between two halves of the experiment or two sessions, not with zero. [Suite2p and CaImAn do not repeat their own result](fair-rule.md) on a second recording either.
