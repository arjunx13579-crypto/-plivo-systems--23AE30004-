# NOTES (design B — block Reed–Solomon FEC)

The sender groups frames into blocks of K=4 and, after each block, sends two
parity packets: P = XOR of the four payloads and Q = XOR of g^i·payload_i over
GF(256), forming a (6,4) MDS code. The receiver forwards every data frame the
instant it arrives (the player keeps first-arrival, so buffering only adds risk),
deduplicates via seq/block-keyed ring buffers, and on each new symbol runs a
RAID-6 erasure decode: one missing frame is rebuilt from P (or divided out of Q),
and any two missing frames of a block are rebuilt from P and Q together.
No feedback path is used — retransmission would cross the hostile relay twice
before it could help. Because a block's parity cannot exist until its last frame
is produced, the first frame of each block sets the delay floor at
(K−1)·20ms + jitter; that latency, not loss coverage, is the binding constraint.

**Grade at delay_ms = 150.** Measured: A@90 = 0.20%, A@100 = 0.13%, A@130 = 0.00%,
B@140 = 0.40%, B@150 = 0.16% misses, all at 1.5× overhead (cap 2.0×).

It breaks when three or more frames are lost within one block of four (a (6,4)
code corrects at most two erasures), and when one-way jitter exceeds ~90ms so the
60ms parity-fill plus jitter overruns the 150ms budget. Shrinking K trades
overhead for lower latency; interleaving blocks would spread bursts but adds
K·(stride) fill delay.
