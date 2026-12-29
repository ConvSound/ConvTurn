# Contributing to ConvTurn

## Share what you hear

Hear something off in the [examples](https://github.com/ConvSound/ConvTurn#listen)?
[Open an issue](https://github.com/ConvSound/ConvTurn/issues/new) with the
singer, the setting and a timestamp. Describe what you hear in your own words.

For a plug-in issue, tell us which DAW and operating system you use and
how to reproduce the problem. If you know the plug-in version, session
sample rate, buffer size and track layout (mono or stereo), include them too.

No recording is required. If you share audio, use a synthetic example or
a recording you have permission to redistribute. Get the speaker's or
singer's consent before sharing a private recording.

We also welcome [questions, suggestions and documentation corrections](https://github.com/ConvSound/ConvTurn/issues).

## Before sending code

ConvTurn is offered under GPL-3.0-only and separately negotiated commercial
terms. Before submitting a patch, contact [Zeng Cheng](mailto:zengcheng_cn@outlook.com)
to discuss its scope, provenance and licensing.

We only merge outside contributions to the dual-licensed codebase after
a separate written contributor agreement authorizes distribution under
both sets of terms. Contributors retain copyright unless explicitly agreed
otherwise. **Opening a pull request, signing off a commit or providing a
GPL-only patch does not by itself grant commercial relicensing rights.**
Do not contribute employer-owned work, third-party code or assets unless
you have the necessary rights. Identify upstream sources and terms.

## Testing

Use Python 3.11 or newer in a virtual environment:

```sh
python -m pip install -e .
python -m unittest discover -s tests -v
```

For DSP changes, describe the audible issue, signal conditions and trade-offs.
Include a focused regression test where possible. Do not replace the demo
recordings or their credits when testing a change.

The optional native checks require a checkout of the
[ConvTurn repository](https://github.com/ConvSound/ConvTurn). Build the
[engine](https://github.com/ConvSound/ConvTurn/blob/main/docs/cpp.md)
and its tests in Release mode.

```sh
cmake -S . -B build/core -DCMAKE_BUILD_TYPE=Release -DCT_TESTS=ON
cmake --build build/core --config Release
ctest --test-dir build/core -C Release --output-on-failure
python cpp/tests/compare.py build/core/cpp/tests/ct_compare --voices
```

With Visual Studio, use `build/core/cpp/tests/Release/ct_compare.exe`
and `build/core/cpp/tests/Release/ct_bench.exe`. The `dsp_math` test compares
the streaming transforms with direct DFTs and convolution with a scalar
reference.

On macOS, check changes to shared DSP code with the default Accelerate
build and a second build configured with `-DCT_PORTABLE=ON`. The second
build also selects VSTGUI when building the plug-in editor.

The comparison sends identical audio, pitch controls and bypass events
through both public interfaces. It checks the maximum and RMS sample
differences. Omit `--voices` for synthetic inputs alone. The plug-in has
[separate host checks](https://github.com/ConvSound/ConvTurn/blob/main/docs/vst3.md#check-a-build).

Run `build/core/cpp/tests/ct_bench 1000` for a local synthetic benchmark.
The argument sets the number of timed blocks per signal. Report the build,
hardware, distribution of callback durations and missed deadlines with
performance changes. Run timing checks separately from other tests.
The optional `ct_bench 1000 audit` and `ct_vst_host <bundle> --audit` probes
require macOS and an available `malloc_logger` hook. Allocation counts are
meaningful only when the probe runs and its positive control succeeds.

The C++ library ships fixed filters so building it requires no Python.
After changing their Python definitions, run `python tools/pressure_coeff.py`
to compare them. Use `--write` to regenerate the header deliberately and
inspect the diff. Filter rounding can vary across SciPy versions.
