# The fair rule

No lossy file gives exactly the same analysis as its original. The question is how much difference is acceptable.

Two recordings of the same activity differ too, because each has its own noise. Suite2p and CaImAn do not find the same cells, traces and events in both. So a second recording is a natural yardstick. **A decoded movie passes when the analysis finds it no further from the movie that was stored than a second recording would be.**

![The trace of one cell in the original, in the decoded movie and in a second recording. The decoded trace correlates with the original at least as well as the second recording does.](assets/rule-light.svg#only-light)
![The trace of one cell in the original, in the decoded movie and in a second recording. The decoded trace correlates with the original at least as well as the second recording does.](assets/rule-dark.svg#only-dark)

The figure shows one cell of a made-up movie. The original is on top, the movie decoded from a file 20 times smaller is in the middle, and a second recording of the same activity with new noise is at the bottom.

## How it is measured

1. **Make a noisier copy and a second recording.** For a recording X, noise e with the statistics of the recording is drawn. The noisier copy is A1 = X + e, and the second recording is X - e. A1 has twice the noise variance of X. The two copies hold the same activity and, when the noise is Gaussian, independent noise.
2. **Store A1** and decode it. The test builds the store from a noisier copy A1 = X + e and compares with A1, as the paper does.
3. **Run the same analysis on the decoded movie, on A1 and on the second recording** with the same settings.
4. **Compare each with A1.** There are nine measures: cells found again, new cells, trace correlation and event F1 score for Suite2p and for CaImAn, and the correlation of traces read with the same masks.
5. **Take the difference** between the decoded movie's value and the second recording's, and its median over all recordings. The lower end of the 95% interval may be at most 0.02 below zero, or 0.005 for correlations.
6. The tenth condition is the size, a median of at least 20 times smaller than A1.

The rule, the program and the settings were frozen before the 40 test recordings were read with it.

## What it does not say

- It is a statement about the typical recording of a collection. It says nothing about a single one.
- The second recordings are simulated. The published verdict uses the corrected noise. The first-noise reading is historical and lives in cavabench results/historical.
- It covers the analyses that were run. An analysis of single pixels, of weak background signals or of the noise itself is not covered.
- It is not the strict rule, near equality with the original itself. A second recording does not pass that one either.
