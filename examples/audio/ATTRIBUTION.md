# Audio credits and processing

All six WAV files in this directory are distributed under the
[Creative Commons Attribution 4.0 International license (CC BY 4.0)](https://creativecommons.org/licenses/by/4.0/),
separately from the code. Retain appropriate credit, link to the license
and indicate changes when sharing the recordings or your adaptations.

## Recordings

Julia Wilkins, Prem Seetharaman, Alison Wahl and Bryan Pardo (2018).
[VocalSet: A Singing Voice Dataset, version 1.2](https://doi.org/10.5281/zenodo.1442513).
Zenodo. The two soloists sing *Row, Row, Row Your Boat* using the
dataset's straight singing technique. Singer IDs and voice types follow
`readme-anon.txt` in the archive.

| Input | Singer | Original path in `VocalSet1-2.zip` |
| --- | --- | --- |
| `male.wav` | M3, tenor | `data_by_singer/male3/excerpts/straight/m3_row_straight.wav` |
| `female.wav` | F2, soprano | `data_by_singer/female2/excerpts/straight/f2_row_straight.wav` |

The [Zenodo record](https://zenodo.org/records/1442513) lists the archive
MD5 as `c5e5efab412637fc94972b93c343a2f0`. Both inputs are complete,
byte-for-byte copies of the original WAVs with new filenames.

## Processing by Zeng Cheng, 2026

ConvTurn 0.3.0 rendered the four processed examples directly from the two
unchanged VocalSet inputs above. Both modes use grouped harmonic shifting
and adjust the levels of shifted harmonics using neighboring spectral peaks.

- `male-plus1.wav` and `female-plus1.wav` raise the pitch by one semitone.
- `male-auto.wav` and `female-auto.wav` apply chromatic pitch correction
  at full strength with an 80 ms smoothing time. Auto adjusts phase and level in
  selected overlaps between corrected and dry audio to reduce cancellation.

[The rendering script](../render.py) preserves the original 44.1 kHz
sample rate, mono channel and sample count. It rounds the internal mix to
16-bit PCM, checks for clipping and applies no loudness adjustment.

Use of these recordings does not imply endorsement by the singers or
dataset creators.
