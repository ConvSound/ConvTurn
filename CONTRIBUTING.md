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
