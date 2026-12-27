# Contributing to ConvTurn

Reports, reproducible examples, documentation corrections and design
discussions are welcome. Please use synthetic examples or recordings you
have permission to share. Never attach a private voice recording without
the necessary consent and redistribution rights.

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

The native checks are optional and run locally on macOS. Build the
[engine](docs/cpp.md) and its tests in Release mode.

```sh
cmake -S . -B build/core -DCMAKE_BUILD_TYPE=Release -DCT_TESTS=ON
cmake --build build/core
ctest --test-dir build/core --output-on-failure
python cpp/tests/compare.py build/core/cpp/tests/ct_compare --voices
```

The comparison sends identical audio, pitch controls and bypass events
through both public interfaces. It checks the maximum and RMS sample
differences. Omit `--voices` for synthetic inputs alone. The plug-in has
[separate host checks](docs/vst3.md).

Run `build/core/cpp/tests/ct_bench 1000` for a local synthetic benchmark.
The argument sets the number of timed blocks per signal. Report the build,
hardware, distribution of callback durations and missed deadlines with
performance changes. Run timing checks separately from other tests.

The C++ library ships fixed filters so building it requires no Python.
After changing their Python definitions, run `python tools/pressure_coeff.py`
to compare them. Use `--write` to regenerate the header deliberately and
inspect the diff. Filter rounding can vary across SciPy versions.
