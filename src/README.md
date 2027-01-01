# ConvTurn for Python

Shift the pitch of a solo voice or correct notes toward a chromatic, major
or natural minor scale. ConvTurn requires Python 3.11+, NumPy 1.26+ and
SciPy 1.12+.

## Install

Download the [Python wheel](https://github.com/ConvSound/ConvTurn/releases/download/v1.0.0/convturn-1.0.0-py3-none-any.whl)
and run these commands from your download folder.

```sh
python -m pip install convturn-1.0.0-py3-none-any.whl
convturn --version
```

If you have the source instead, run `python -m pip install .` in the
directory containing `pyproject.toml`.

## Process a recording

Use a mono integer PCM WAV file and a new output path for each command.

```sh
convturn pitch voice.wav raised.wav --semitones 1
convturn auto voice.wav tuned.wav --mode singing --key C --scale major
```

Singing mode tracks the center of a note at 44.1 or 48 kHz. Speech mode
follows the measured pitch and supports sample rates from 16 to 96 kHz.

## Use NumPy arrays

For a mono recording at 44.1 or 48 kHz, try both effects on the same input.

```python
from convturn import auto_tune, pitch_shift

def process(samples, sample_rate):
    lowered = pitch_shift(samples, sample_rate, semitones=-0.5)
    tuned = auto_tune(samples, sample_rate, mode="singing", strength=0.7)
    return lowered, tuned
```

Pass mono floating-point samples shaped `(n,)` or `(n, 1)`. Both functions
preserve the input shape and return float32 audio. For block processing,
`convturn.Stream` accepts 256 mono samples at a time at 48 kHz.

The [ConvTurn repository](https://github.com/ConvSound/ConvTurn) includes
listening examples, streaming code, the C++ engine and the VST3 plug-in.
