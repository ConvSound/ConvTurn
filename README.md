# ConvTurn

**Pitch shifting and automatic pitch correction for a single vocal line.**

ConvTurn is a Python library from ConvSound Studio. Shift a recording
by a fixed interval, tune a melody to a scale, or vary the pitch ratio
sample by sample. Its [streaming engine](#streaming) is designed for
real-time processing.

## Listen

Two singers perform *Row, Row, Row Your Boat* a cappella. **Pitch +1**
raises the whole take by one semitone. **Auto** follows the center of
each sung note and corrects it toward the nearest chromatic pitch,
leaving room for vibrato.

| Singer | Original | Pitch +1 | Auto |
| --- | --- | --- | --- |
| M3 · Tenor · 14.12 s | [Dry](examples/audio/male.wav) | [+1](examples/audio/male-plus1.wav) | [Singing](examples/audio/male-auto.wav) |
| F2 · Soprano · 14.94 s | [Dry](examples/audio/female.wav) | [+1](examples/audio/female-plus1.wav) | [Singing](examples/audio/female-auto.wav) |

ConvTurn 0.8.0 rendered both versions without gain adjustment. Auto uses
full strength and 14 ms smoothing. Each processed take is within 0.05 dB
of its original whole-file RMS level.

All six files are mono 44.1 kHz PCM16 WAVs.
[VocalSet 1.2](https://doi.org/10.5281/zenodo.1442513)
provides the recordings under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
See [recording credits and processing details](examples/audio/ATTRIBUTION.md).

## Quick start

Requires Python 3.11+, NumPy 1.26+ and SciPy 1.12+. Run from the repository root.

```sh
python -m pip install .
convturn pitch examples/audio/male.wav raised.wav --semitones 1
convturn auto examples/audio/female.wav tuned.wav --mode singing
```

The CLI reads mono integer PCM WAV files (8, 16, 24 or 32 bit). It keeps
the input sample rate and PCM width, clips to the output range and refuses
to overwrite an existing file.

## Process a clip in Python

```python
import numpy as np
from scipy.io import wavfile
from convturn import auto_tune, pitch_shift

rate, pcm = wavfile.read("examples/audio/female.wav")
x = pcm.astype(np.float32) / 32768.0

lower = pitch_shift(x, rate, semitones=-0.5)
tuned = auto_tune(x, rate, mode="singing", key="Bb", scale="minor", strength=0.7)
```

Both functions accept finite floating-point samples shaped `(n,)` or
`(n, 1)`, normally in `[-1, 1]`. They return float32 samples with the
same shape and duration, without normalization or clipping.

- **Pitch** accepts fractional shifts from −12 to +12 semitones. Zero returns a copy.
- **Auto** defaults to `speech` (80 ms), which follows the measured pitch.
  Use `singing` (14 ms) for sustained notes and vibrato. Set `retune_ms`
  to change the smoothing time.
- Choose `chromatic` (default), `major` or natural `minor`. For major and
  minor, set `key` to a note such as `C`, `F#` or `Bb`. `strength` controls
  the fraction of the pitch correction, from 0 (dry) to 1 (full).

## Streaming

Create one `Stream` per voice. Pass **256 mono samples at 48 kHz** as a
one-dimensional float array. Each call returns 256 float64 samples for
the same time interval. The ratio is a linear frequency multiplier from
0.8 to 1.2.

```python
from convturn import Stream

def shift(blocks):
    voice = Stream()
    for block in blocks:
        yield voice.process(block, ratio=2 ** (1 / 12))
```

To vary the pitch within a block, pass a 256-element array as `ratio`.
A ratio of 1 stops further phase displacement and preserves the phase
already accumulated. For automatic correction, create `Stream("singing")`
or `Stream("speech")` and call `voice.process(block)` without a ratio.

### Real-time behavior

**No lookahead beyond the current block.** Pitch and Auto use up to
2,048 samples for harmonic analysis. The window ends at the last sample
of the current block, so neither mode waits for the next one. To keep
tracking the voice while monitoring the dry signal, pass `bypass=True`.

At 48 kHz, a new block arrives every **5.33 ms**. The Python
implementation does not reliably meet that processing deadline.
Monitoring latency also depends on host and audio device buffers.

## How it works

ConvTurn estimates harmonic spacing from repeated cycles in the voice.
It measures the original harmonics and builds a second estimate for the
shifted sound. A shared phase clock moves the harmonics together. As they
move, the processor adjusts their levels to keep the broad spectral peaks
of the voice near their original frequencies.

The output starts with the input waveform. ConvTurn subtracts the
estimated source harmonics and adds the shifted ones. Breath and other
unmodeled detail stay in the original waveform.

For complete clips, the block processor handles Auto and pitch ratios
of 0.8–1.2 at 44.1 and 48 kHz. It resamples 44.1 kHz audio to 48 kHz
internally and converts the result back. For shifts outside that range
or other sample rates from 16 to 96 kHz, it uses a frame-based renderer.
Singing mode requires 44.1 or 48 kHz. Large shifts and ambiguous notes
can produce artifacts.

## Reproduce the examples

Run the [render script](examples/render.py) from the repository root with
a new output directory.

```sh
python examples/render.py renders
```

The bundled examples used these versions.

| Component | Version |
| --- | --- |
| CPython | 3.11.15 |
| NumPy | 2.4.3 |
| SciPy | 1.17.1 |

## Credits and licensing

[Shuyang Zhao’s childrenize](https://github.com/zhao-shuyang/childrenize)
was an early motivation for ConvTurn.

ConvTurn is available under [GPL-3.0-only](LICENSE).
For a separate commercial license, contact
[Zeng Cheng](mailto:zengcheng_cn@outlook.com).
See [licensing terms](LICENSING.md), [trademarks](TRADEMARKS.md),
[software citation](CITATION.cff) and [contributing](CONTRIBUTING.md).
