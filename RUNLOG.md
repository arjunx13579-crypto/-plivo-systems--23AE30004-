# RUNLOG — The Flaky Network (design B: block Reed–Solomon FEC)

Approach: frames grouped into blocks of **K=4**; after each block the sender
emits two parity packets **P** (plain XOR) and **Q** (GF(256) g^i-weighted XOR).
Together they form a (6,4) MDS code — the receiver can rebuild **any two** lost
frames of a block. Recovery is per-block erasure decode (RAID-6 P+Q), not a
sliding XOR chain.

| # | profile | delay_ms | dur | miss % | overhead | result | what it shows |
|---|---------|----------|-----|--------|----------|--------|---------------|
| 1 | A | 100 | 20s | 2.20% | 1.51x | INVALID | Decode works but parity for a block's first frame arrives ~60ms late (parity is only sent after the 4th frame). At 100ms the A-jitter tail (≤40) plus 60 blows the budget for idx-0 losses. |
| 2 | A | 200 | 20s | 0.00% | 1.51x | VALID | Latency removed → **zero** misses. Confirms the RAID-6 two-erasure decode is correct; the only failure mode is parity latency, not coding. |
| 3 | A | 130 | 30s | 0.00% | 1.51x | VALID | Comfortable. |
| 4 | A | 100 | 30s | 0.13% | 1.51x | VALID | A's practical floor. |
| 5 | A | 90 | 30s | 0.20% | 1.51x | VALID | Edge of A. Below this, idx-0 losses miss faster than 1%. |
| 6 | B | 140 | 30s | 0.40% | 1.55x | VALID | B's floor: B jitter ≤80 + 60ms parity latency ≈ 140ms budget for a first-in-block loss. |
| 7 | B | 150 | 25s | 0.16% | 1.55x | VALID | **Grade at 150** — one frame-time of headroom over the 140 floor for unseen jitter. |

## Reading of the numbers
- **Overhead is fixed at (K+2)/K = 1.5×** by construction (6 equal packets per 4
  frames); measured 1.51–1.55× including the harness seq bytes. Well under 2.0×,
  so K could even drop to 3 (1.67×) for lower latency if a profile demanded it.
- **The binding constraint is parity latency, not loss coverage.** Block P+Q
  handles any 2 erasures per block, so single and double losses (and the 1%
  bursts that put 2 in a block) all recover — but the parity for frame `4b`
  cannot exist until frame `4b+3` is produced, 60ms later. So the first frame of
  each block sets the delay floor at `(K−1)·20 + jitter_max`.
- **This is the deliberate contrast with the pairwise-XOR design** (see the other
  submission): that one recovers with only 1–2 frames of latency and grades at
  110ms on B, but chains break on ≥3-bursts; this block-RS design tolerates any
  2 arbitrary erasures per block cleanly but pays ~40ms more delay for the block
  fill. Two honest points on the delay-vs-robustness curve.
