# ConvTurn

**Pitch shifting and automatic note correction for a single vocal line.**
ConvTurn is an offline Python processor from ConvSound Studio. Use **Pitch**
for a fixed interval, including fractional semitones, or **Auto** to pull
detected notes toward a chromatic, major or natural minor scale.

This is an early release for isolated, monophonic vocals. It is not a
real-time plug-in, a source separator or a polyphonic pitch editor.

## Listen

Two singers perform *Row, Row, Row Your Boat* a cappella. ConvTurn 0.3.0
processed the same dry take in both modes for each singer.
**Pitch** raises it by one semitone.
**Auto** corrects it toward the nearest chromatic note at full strength
with 80 ms smoothing.

| Singer | Input | Pitch +1 | Auto |
| --- | --- | --- | --- |
| M3 · Tenor · 14.12 s | [Dry](examples/audio/male.wav) | [+1](examples/audio/male-plus1.wav) | [Auto](examples/audio/male-auto.wav) |
| F2 · Soprano · 14.94 s | [Dry](examples/audio/female.wav) | [+1](examples/audio/female-plus1.wav) | [Auto](examples/audio/female-auto.wav) |

All six files are mono 44.1 kHz PCM16 WAVs. No gain adjustment was applied.
Relative to the input, whole-file RMS changes by −0.41 dB (Pitch) and
−0.29 dB (Auto) for M3, and −0.10 dB in both modes for F2.
Match playback levels when comparing timbre.

The recordings come from [VocalSet 1.2](https://doi.org/10.5281/zenodo.1442513)
under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
See [credits, source paths and processing](examples/audio/ATTRIBUTION.md).

## Install

ConvTurn requires Python 3.11+, NumPy 1.26+ and SciPy 1.12+.
Run these commands from the repository root.

```sh
python -m pip install .
convturn --version
```

Processing runs locally without model downloads. The demo script and
recordings are included only in the Git repository.

## Command line

```sh
convturn pitch examples/audio/male.wav raised.wav --semitones 1
convturn auto examples/audio/female.wav tuned.wav
convturn auto examples/audio/female.wav tuned-minor.wav --key Bb --scale minor --strength 0.7 --retune-ms 45
```

Use `python -m convturn` instead of `convturn` if the console script is
not on your PATH. Use a new output path for every run. The CLI reads
mono integer PCM WAV (8, 16, 24 or 32 bit) with a standard or extensible
RIFF/WAVE header. Floating-point WAV input is unsupported.
The output keeps the sample rate and PCM container width. Processing uses
float32 audio, so a 32-bit integer round trip is not bit-exact. Leave
headroom because the CLI clips to the PCM range when writing.

## Python

```python
from scipy.io import wavfile
import numpy as np
from convturn import auto_tune, pitch_shift

rate, pcm = wavfile.read("examples/audio/female.wav")  # bundled PCM16
x = pcm.astype(np.float32) / 32768.0
raised = pitch_shift(x, rate, semitones=1.0)
corrected = auto_tune(x, rate, key="D", scale="major", strength=0.8, retune_ms=60)

# Save floating-point WAVs for use in a DAW.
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

At **44.1 and 48 kHz**, Auto and small fixed shifts use the new grouped
harmonic renderer. For Pitch, the range is a frequency ratio of 0.8–1.2
(about −3.86 to +3.16 semitones). Larger fixed shifts and all other sample
rates retain the 0.2.0 renderer. Input audio stays at its original sample rate.

| Control | Behavior |
| --- | --- |
| `pitch_shift(..., semitones)` | −12 to +12. Positive raises pitch. Zero still runs analysis and resynthesis. Small shifts are the main target. |
| `auto_tune(..., key="C", scale="chromatic")` | `chromatic` snaps to any semitone. For `major` or natural `minor`, choose a root such as `C`, `F#` or `Bb`. A4 is 440 Hz. |
| `strength=1.0` | Fraction of the desired pitch correction, not a wet/dry mix. Zero bypasses correction. |
| `retune_ms=80.0` | Nonnegative smoothing time constant for the correction in cents. Zero updates immediately. |

## Reproduce the demos

Run the [rendering script](examples/render.py) from the repository root
to regenerate the four processed WAVs. It checks for clipping before
writing each PCM16 file. The output directory must not already exist.
The script rounds the internal mix directly to PCM16. Going through the
public float32 array first can change a few samples by one PCM step.

```sh
python examples/render.py renders
```

The bundled demos were rendered with these versions.

| Component | Version |
| --- | --- |
| CPython | 3.11.15 |
| NumPy | 2.4.3 |
| SciPy | 1.17.1 |

## How it works

1. **Track partials.** Estimate instantaneous frequencies from the STFT,
   refine reliable peaks and associate them across frames. A harmonic grid
   helps propose and continue weak partials without forcing every frequency
   onto a harmonic multiple. Both modes search up to 1,000 Hz for the
   grid fundamental. When grids score nearly equally, the search favors
   the higher fundamental. A peak close to a track's predicted frequency
   can stay on that track even if its harmonic number changes.
   For closely spaced harmonics, neighboring main lobes can raise the
   local background estimate. If the grid is reliable and the first two
   harmonics are present, the renderer rechecks local peaks with a narrower
   sinusoidal fit. For well-separated harmonics, it also checks for weak
   peaks below 1 kHz. Auto chooses the current note before these extra
   peaks enter the tracker.
2. **Choose the shift.** Pitch supplies a constant ratio. Auto estimates
   the fundamental from observed partials, chooses a scale degree with
   hysteresis and smooths the correction. Both drive the same oscillator
   bank. For continuous low partials, the renderer advances phase using
   the average pitch ratio between adjacent window centers.
3. **Follow attacks and releases.** A joint sinusoidal fit estimates how
   the amplitude of each resolved low partial changes within a window.
   In the midrange, neighboring harmonics can share a phase reference.
   When several fade together, the renderer limits their output levels
   while keeping their tracks available for the next frame. A cepstral
   envelope guides formant-aware amplitude remapping.
4. **Shift harmonic groups.** Where the spectrum supports a regular spacing,
   the new renderer moves neighboring harmonics together. It carries phase
   across changes in spacing and estimates the level at each destination
   from nearby harmonics. For widely spaced harmonics, a local quadratic
   fit to log levels avoids an abrupt slope change near zero shift. The
   gain adjustment is limited to ±6 dB.
5. **Recombine the sound.** The oscillators synthesize partials directly
   in the time domain. The renderer shifts nearby spectral texture with
   each partial and remaps the remaining residual by frequency band.
   Local gradient-heap (GH) phase reconstruction acts on this residual
   around attacks and on selected steady high-frequency carriers. At
   20 kHz or below, the residual uses instantaneous frequency alone.
   The grouped renderer also follows periodic changes in high-band energy.
   Weighted overlap-add combines the frames. When Auto loses a usable
   note, it returns to the dry signal while tracking continues. Auto can
   adjust the phase and level of overlapping frames at both transitions.

Large shifts, rapid note changes and ambiguous voicing can produce artifacts
or wrong note choices. Some downward shifts can leave energy near
the original pitch. Brief level dips can still occur at Auto transitions.
The grouped renderer can require 5,632 input samples before the first
output block (about 117 ms at 48 kHz or 128 ms at 44.1 kHz), excluding
computation and device latency.
The Python API processes complete clips offline.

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
> vocals. Version 0.3.0, ConvSound Studio, 2026. Software.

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
