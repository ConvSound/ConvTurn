# ConvTurn

**Pitch shifting and automatic note correction for a single vocal line.**
ConvTurn is an offline Python processor from ConvSound Studio. Use **Pitch**
for a fixed interval, including fractional semitones, or **Auto** to pull
detected notes toward a chromatic, major or natural minor scale.

This is an early release for isolated, monophonic vocals. It is not a
real-time plug-in, a source separator or a polyphonic pitch editor.

## Listen

Two singers perform *Row, Row, Row Your Boat* a cappella. Both outputs
in each row use that singer's dry take. **Pitch** raises it by one semitone.
**Auto** corrects it toward the nearest chromatic note at full strength
with 80 ms smoothing.

| Singer | Input | Pitch +1 | Auto |
| --- | --- | --- | --- |
| M3 · Tenor · 14.12 s | [Dry](examples/audio/male.wav) | [+1](examples/audio/male-plus1.wav) | [Auto](examples/audio/male-auto.wav) |
| F2 · Soprano · 14.94 s | [Dry](examples/audio/female.wav) | [+1](examples/audio/female-plus1.wav) | [Auto](examples/audio/female-auto.wav) |

All six files are mono 44.1 kHz PCM16 WAVs. No gain adjustment was applied.
Relative to the input, whole-file RMS changes by −0.85 dB (Pitch) and
−0.81 dB (Auto) for M3, and +0.10 dB (Pitch) and −0.04 dB (Auto) for F2.
Match playback levels when comparing timbre.

The recordings come from [VocalSet 1.2](https://doi.org/10.5281/zenodo.1442513)
under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
See [credits, source paths and processing](examples/audio/ATTRIBUTION.md).

## Install

Use Python 3.11 or newer. From the repository root, in a virtual environment:

```sh
python -m pip install .
convturn --version
```

ConvTurn requires NumPy 1.26+ and SciPy 1.12+. Processing is local and requires
no model downloads. The demo script and audio are available in the Git
repository only. They are excluded from both the source distribution and wheel.

### Tested environment

The bundled demos and local tests used the `pv` Conda environment:

| Component | Version |
| --- | --- |
| CPython | 3.11.15 |
| NumPy | 2.4.3 |
| SciPy | 1.17.1 |

Conda is optional.

## Command line

```sh
convturn pitch examples/audio/male.wav raised.wav --semitones 1
convturn auto examples/audio/female.wav tuned.wav
convturn auto vocal.wav tuned-minor.wav --key Bb --scale minor --strength 0.7 --retune-ms 45
```

Use `python -m convturn` instead of `convturn` if the console script is
not on your PATH. Use a new output path for every run. The CLI reads
mono integer PCM WAV (8, 16, 24 or 32 bit) with a standard or extensible
RIFF/WAVE header. It rejects floating-point WAV files, even in bypass mode.
The output keeps the sample rate and PCM container width. Processing uses
float32 audio, so a 32-bit integer round trip is not bit-exact. Leave
headroom: the CLI clips to the PCM range when writing.

## Python

```python
from scipy.io import wavfile
import numpy as np
from convturn import auto_tune, pitch_shift

rate, pcm = wavfile.read("examples/audio/female.wav")  # bundled PCM16
x = pcm.astype(np.float32) / 32768.0
raised = pitch_shift(x, rate, semitones=1.0)
corrected = auto_tune(x, rate, key="D", scale="major", strength=0.8, retune_ms=60)

# Float WAV for a DAW or the Python API, not for the integer-only CLI.
wavfile.write("raised-float.wav", rate, raised)
wavfile.write("corrected-float.wav", rate, corrected)
```

Both functions take finite floating-point samples, nominally in `[-1, 1]`,
with shape `(n,)` or `(n, 1)`. They return a float32 array of the same
shape and duration, without normalization or clipping. The accepted integer
sample rate is 16,000–96,000 Hz. Both modes increase the analysis window
and hop at higher sample rates so low harmonics remain resolvable:

| Sample rate | Window (samples) | Hop (samples) |
| --- | ---: | ---: |
| 16 to 48 kHz, including 44.1 kHz | 2048 | 512 |
| Above 48 through 72 kHz | 3072 | 768 |
| Above 72 through 96 kHz, including 88.2 kHz | 4096 | 1024 |

| Control | Behavior |
| --- | --- |
| `pitch_shift(..., semitones)` | −12 to +12. Positive raises pitch. Zero still runs analysis and resynthesis. Small shifts are the main target. |
| `auto_tune(..., key="C", scale="chromatic")` | `chromatic` snaps to any semitone. For `major` or natural `minor`, choose a root such as `C`, `F#` or `Bb`. A4 is 440 Hz. |
| `strength=1.0` | Fraction of the desired pitch correction, not a wet/dry mix. Zero bypasses correction. |
| `retune_ms=80.0` | Nonnegative smoothing time constant for the correction in cents. Zero updates immediately. |

From a Git checkout, run `python examples/render.py renders` to regenerate
the four wet demos. The output directory must not already exist.
See [the example](examples/render.py) for PCM16 conversion with a clipping check.

## How it works

1. **Track partials.** Estimate instantaneous frequencies from the STFT,
   refine reliable peaks and associate them across frames. A harmonic grid
   helps propose and continue weak partials without forcing every frequency
   onto a harmonic multiple. Both modes search up to 1,000 Hz for the
   grid fundamental. When grids score nearly equally, the search favors
   the higher fundamental. A peak close to a track's predicted frequency
   can stay on that track even if its harmonic number changes.
   For closely spaced harmonics, neighboring main lobes can raise the
   local background estimate. When both of the
   first two harmonics are observed and the grid is reliable, the renderer
   rechecks local peaks with a narrower sinusoidal fit. These extra peaks
   do not vote on Auto's target note.
2. **Choose the shift.** Pitch supplies a constant ratio. Auto reads note F0
   from observed partials, chooses a scale degree with hysteresis and smooths
   the correction. It does not run an external pitch tracker. Frames without
   a usable note pass through in Auto while analysis state keeps advancing.
3. **Resynthesize and recombine.** Move the tracked sinusoids with an
   oscillator bank. Continuing oscillators advance their phase between
   window centers to keep overlapping frames aligned as pitch changes.
   A cepstral envelope guides formant-aware amplitude remapping.
   Move associated ridge texture with its partial. Process the
   remaining waveform residual separately with band-dependent IF remapping
   and gains, then recombine all three signals by weighted overlap-add.
   Local gradient-heap (GH) phase reconstruction acts on the remaining
   residual around detected attacks and on selected steady high-frequency
   carriers, not on the partials. At sample rates of 20 kHz or below, the
   residual uses the standard IF path without GH.

Large shifts, rapid note changes and ambiguous voicing can produce artifacts
or wrong note choices. The hop is not an end-to-end latency measurement.

## Acknowledgements

[Shuyang Zhao's childrenize](https://github.com/zhao-shuyang/childrenize)
was an early motivation. [stftPitchShift](https://github.com/jurihock/stftPitchShift)
provided a reference for STFT pitch processing. The harmonic branch draws on
McAulay and Quatieri's [sinusoidal speech model](https://doi.org/10.1109/TASSP.1986.1164910).
These references identify technical influences, not endorsements.

## Citation

If you use ConvTurn in a paper or technical document, a citation or
acknowledgement is appreciated, not required. See [CITATION.cff](CITATION.cff)
and record the version used. For example:

> Zeng Cheng. ConvTurn: IF-domain pitch shifting and scale correction for solo
> vocals. Version 0.1.1, ConvSound Studio, 2026. Software.

## Licensing and contributions

- **Open source:** [GNU GPL version 3 only](LICENSE) (`GPL-3.0-only`).
  Commercial use is allowed under the GPL.
- **Commercial license:** for alternative terms, including proprietary
  distribution, contact [Zeng Cheng](mailto:zengcheng_cn@outlook.com?subject=ConvTurn%20commercial%20license)
  at **zengcheng_cn@outlook.com**. See [licensing details](LICENSING.md).
- **Brand:** the code license grants no trademark rights in the ConvSound
  Studio or ConvTurn names or logos. See [names and marks](TRADEMARKS.md).
- **Audio:** separate [CC BY 4.0 credits and terms](examples/audio/ATTRIBUTION.md).

See [CONTRIBUTING.md](CONTRIBUTING.md) for local tests and contributor
licensing before submitting patches.
