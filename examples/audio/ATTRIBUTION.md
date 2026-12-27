# Audio credits and processing

All eight WAV files in this directory are distributed under the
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

ConvTurn 0.9.0 renders three comparisons for each take. The first two
match the original 0.8.0 renders byte for byte in the example environment.

- `male-plus1.wav` and `female-plus1.wav` raise the pitch by one semitone.
- `male-auto.wav` and `female-auto.wav` use Singing mode to correct the
  center of each note toward the nearest chromatic pitch (A4 = 440 Hz)
  at full strength with a 14 ms smoothing time.
- `male-curve.wav` follows a continuous pitch curve over one full sine
  cycle, going from unison to +2 semitones, through unison to −2 and back.
- `female-major.wav` uses Singing mode in C major at 70% strength with
  40 ms smoothing.

[The rendering script](../render.py) reads the original mono PCM16 inputs.
ConvTurn resamples each take from 44.1 to 48 kHz, processes 256 samples
at a time, then resamples back to 44.1 kHz and trims to the original
sample count. Both conversions use SciPy’s polyphase resampler. The script
rounds the returned float32 samples to PCM16 and checks for clipping.
No gain adjustment was applied.

Use of these recordings does not imply endorsement by the singers or
dataset creators.
