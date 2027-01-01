# ConvTurn

**Pitch shifting and automatic pitch correction for a single vocal line.**

[Listen to the examples](https://convsound.com/convturn/#listen) · [Try your own recording](https://convsound.com/convturn/#try) · [Download the offline player](https://github.com/ConvSound/ConvTurn/releases/download/v1.0.0/ConvTurn-Listening-Room.html)

In **Your take**, choose a file and click **Render** to process it locally in your browser.
For real-time pitch shifting and tuning in a DAW, install **ConvTurn RT**.

| VST3 download · 1.0.0 | Installation folder |
| --- | --- |
| [macOS 13+ · Apple silicon and Intel](https://github.com/ConvSound/ConvTurn/releases/download/v1.0.0/ConvTurnRT-1.0.0-macOS-Universal.zip) | `~/Library/Audio/Plug-Ins/VST3/` |
| [Windows x64](https://github.com/ConvSound/ConvTurn/releases/download/v1.0.0/ConvTurnRT-1.0.0-Windows-x64.zip) | `C:\Program Files\Common Files\VST3\` |
| [Linux x86_64 · X11](https://github.com/ConvSound/ConvTurn/releases/download/v1.0.0/ConvTurnRT-1.0.0-Linux-x86_64.zip) | `~/.vst3/` |

Quit your DAW, unzip the download and copy the entire `ConvTurnRT.vst3`
folder to the location above. Reopen your DAW and rescan VST3 plug-ins.

[Installation guide](docs/vst3.md#installation) · [Plug-in controls](#vst3-plug-in) · [Python and CLI](#python-and-cli) · [C++ engine](#c-engine) · [Release notes](https://github.com/ConvSound/ConvTurn/releases/tag/v1.0.0)

## Listen

Two singers perform *Row, Row, Row Your Boat* a cappella. Pitch raises the
take by one semitone. Auto corrects the center of each sung note toward the
nearest chromatic pitch, leaving room for vibrato.

| Singer | Original | Pitch | Auto | More controls |
| --- | --- | --- | --- | --- |
| M3 · Tenor | [Dry](examples/audio/male.wav) | [+1](examples/audio/male-plus1.wav) | [Singing](examples/audio/male-auto.wav) | [Continuous ±2 semitones](examples/audio/male-curve.wav) |
| F2 · Soprano | [Dry](examples/audio/female.wav) | [+1](examples/audio/female-plus1.wav) | [Singing](examples/audio/female-auto.wav) | [C major · 70%](examples/audio/female-major.wav) |

Open the downloaded HTML file in a browser to compare the takes in sync.
Press **Space** to play, **1–4** to switch versions and **Set in** and
**Set out** to loop a phrase. Press **Esc** to clear the loop.
To build the same player from source, run `python examples/listen.py player.html`
from the repository root.

The [VocalSet 1.2](https://doi.org/10.5281/zenodo.1442513) recordings and
adaptations are available under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
All eight WAVs are mono 44.1 kHz PCM16. ConvTurn 1.0.0 rendered the six
comparisons at the original length, with no gain adjustment.
[Recording credits and processing details](examples/audio/ATTRIBUTION.md)

## Python and CLI

To process your own WAV file, [install the wheel](src/README.md#install).
The package requires Python 3.11+, NumPy 1.26+ and SciPy 1.12+.
To try the bundled examples, run these commands from the repository root.

```sh
python -m pip install .
convturn pitch examples/audio/male.wav raised.wav --semitones 1
convturn auto examples/audio/female.wav tuned.wav --mode singing
```

The CLI uses the Python engine with SciPy resampling, so individual samples
can differ from the bundled WAVs. To reproduce those files, use the
[C++ renderer](#reproduce-the-examples).

The CLI accepts mono integer PCM WAV files (8, 16, 24 or 32 bit), preserves
the input sample rate and PCM width, clips to the output range and refuses
to overwrite an existing file.

### Process a recording

```python
import numpy as np
from scipy.io import wavfile
from convturn import auto_tune, pitch_shift

rate, pcm = wavfile.read("examples/audio/female.wav")
x = pcm.astype(np.float32) / 32768.0

lower = pitch_shift(x, rate, semitones=-0.5)
tuned = auto_tune(x, rate, mode="singing", key="C", scale="major",
                  strength=0.7, retune_ms=40)
```

Both functions accept finite floating-point samples shaped `(n,)` or
`(n, 1)`, normally in `[-1, 1]`. They return float32 samples with the same
shape and duration, without normalization or clipping.

- **Pitch** accepts fractional shifts from −12 to +12 semitones.
- **Auto** defaults to `speech` (80 ms), which follows the observed pitch.
  Use `singing` (14 ms) for sustained notes and vibrato. Adjust the smoothing
  time with `retune_ms`.
- Choose `chromatic` (default), `major` or natural `minor`. Set `key` to a
  note such as `C`, `F#` or `Bb`. Set `strength` from 0 (dry) to 1 (full).

At 44.1 and 48 kHz, Auto and pitch ratios from 0.8 to 1.2 use the streaming
engine. The clip API resamples 44.1 kHz internally. Wider shifts and other
rates from 16 to 96 kHz use a frame-based renderer. Singing mode requires
44.1 or 48 kHz. Large shifts and overlapping voices can produce artifacts.

### Streaming

```python
from convturn import Stream

def shift(blocks):
    voice = Stream()
    for block in blocks:
        yield voice.process(block, ratio=2 ** (1 / 12))
```

Pass **256 mono samples at 48 kHz** as a one-dimensional float array.
Each call returns 256 float64 samples for the same time interval. Supply a
linear ratio from 0.8 to 1.2, or an array of 256 ratios for sample-by-sample
control. See the [pitch curve example](examples/python/controls.py).

For Auto, use `Stream("singing")` or `Stream("speech")` with the same note
controls as the clip API and omit the ratio. Use one instance per voice.
Call `voice.reset()` after a seek or before starting a new take.

## C++ engine

The C++20 engine uses Apple Accelerate on macOS and a portable C++
implementation on Windows and Linux. Build it independently of Python
and the VST3 SDK with CMake 3.25 or later.

```sh
cmake -S . -B build/core -DCMAKE_BUILD_TYPE=Release
cmake --build build/core --config Release
```

The [C++ guide](docs/cpp.md) covers linking, Auto settings, reset, bypass
and a [complete stream example](examples/cpp/stream.cpp).

## VST3 plug-in

[![ConvTurn RT in Auto Singing mode, C major, 40 ms and 70% strength](docs/images/vst3.png)](docs/vst3.md)

Use ConvTurn RT on a **mono or stereo vocal track** at **44.1, 48, 88.2
or 96 kHz**. Shift the voice by a fixed interval, automate **Pitch** in
your DAW or tune a melody to a scale.

On a stereo track, each channel has its own pitch tracker and synthesis
engine. Both follow the same controls. For a wide vocal effect, place the
plug-in before stereo reverb or doubling.

The dial controls **Pitch** in Manual mode and **Retune** in Auto. Singing
and Speech remember separate times (14 and 80 ms by default). Choose a
**Key** and **Scale**, then adjust **Strength** from dry to full correction.
Use **Bypass** to hear the original while pitch tracking continues.
Hosts can automate all eight parameters, including mode and bypass.

The macOS editor uses AppKit. Windows and Linux use VSTGUI.
[VST3 guide](docs/vst3.md) · [Build from source](docs/vst3.md#build-the-plug-in)

## Real-time behavior

Both streaming implementations analyze up to 2,048 samples ending at the
last sample of the current block. Neither waits for the next block.
At 48 kHz a new block arrives every **5.33 ms**. Python does not reliably
meet that deadline.

The VST3 plug-in reports 256 samples of latency at 48 kHz and about 8 ms
at 44.1, 88.2 and 96 kHz. At other rates it returns delayed dry audio.

Start with a host buffer of **256 samples at 44.1 or 48 kHz** or **512 at
88.2 or 96 kHz**. Device buffers and host scheduling affect monitoring
latency. The [plug-in delay](docs/vst3.md#timing-and-automation) stays
the same when you change the buffer size.

[How the algorithm works](docs/algorithm.md) · [Manual checks and benchmarks](CONTRIBUTING.md#testing)

## Reproduce the examples

Build the [portable C++20 renderer](examples/cpp/render.cpp) and use the
[Python script](examples/render.py) to read and write the WAVs. Install
NumPy and SciPy as described [above](#python-and-cli). Choose a new output
directory so the bundled recordings stay intact.

```sh
cmake -S . -B build/listen -DCT_PORTABLE=ON -DCT_EXAMPLES=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/listen --config Release --target ct_render
python examples/render.py renders --renderer build/listen/ct_render
```

With Visual Studio, pass `build/listen/Release/ct_render.exe`. The reference
build used Apple Clang 21.0.0 on macOS arm64 with CPython 3.11.15,
NumPy 2.4.3 and SciPy 1.17.1. Math libraries can affect the last bit of
individual samples.

To try the [Python API](#python-and-cli) on the same material, install
ConvTurn and run `python examples/render.py python-renders`.

## Credits and licensing

[Shuyang Zhao’s childrenize](https://github.com/zhao-shuyang/childrenize)
was an early motivation for ConvTurn.

ConvTurn is developed by ConvSound Studio and available under
[GPL-3.0-only](LICENSE). For a separate commercial license, contact
[Zeng Cheng](mailto:zengcheng_cn@outlook.com).
See [licensing terms](LICENSING.md), [trademarks](TRADEMARKS.md),
[software citation](CITATION.cff) and [contributing](CONTRIBUTING.md).
