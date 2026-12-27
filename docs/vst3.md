# ConvTurn RT · VST3 preview

Use a **mono track in a 48 kHz session** on an Apple Silicon Mac. At other
positive sample rates, the plug-in passes the dry signal through the same
delay. Stereo buses are unsupported.

![ConvTurn RT in Manual mode, raising the voice by one semitone](images/vst3.png)

## Build the plug-in

Use macOS 13 or later, Apple Clang with the macOS SDK, CMake 3.25 or later,
Ninja and Git. The native editor uses AppKit. The build needs no Python
interpreter or audio device.

From the repository root, fetch the [Steinberg VST3 SDK](https://github.com/steinbergmedia/vst3sdk/tree/v3.8.1_build_84)
once into a new directory. The helper checks the pinned revision and fetches
the four submodules used by these targets.

```sh
sh plugins/vst3/fetch-sdk.sh build/vst3/vst3sdk
cmake -S . -B build/vst3 -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCT_PLUGIN=ON
cmake --build build/vst3 --target ConvTurnRT
```

With an existing checkout, skip the first command and add
`-DCT_SDK=/path/to/vst3sdk` to the configure command. The checkout must include
`base`, `cmake`, `pluginterfaces` and `public.sdk`. Configure with
`-DCT_EDITOR=OFF` to use only the host's generic parameter controls.

The build creates `build/vst3/VST3/Release/ConvTurnRT.vst3` and signs it
ad hoc for local use. It leaves your plug-in folders unchanged. To load the
effect, point your host at the build output or copy the complete bundle to
`~/Library/Audio/Plug-Ins/VST3/` and rescan. Keep only one copy in the host's
search paths. Look for **ConvTurn RT** under **ConvSound**.

### Try the editor without a DAW

With the native editor enabled, you can load the plug-in's actual view in a
silent preview app. Keep the app beside the build's `VST3` folder.

```sh
cmake --build build/vst3 --target ct_editor_host
open "build/vst3/ConvTurn Preview.app"
```

## Controls

- **Manual** shifts pitch from 0.8× to 1.2× (about −3.86 to +3.16 semitones).
  Type a value in the readout or drag the dial vertically. Hold Shift to
  fine-tune. Double-click the dial to return to zero.
- **Auto Singing** follows the center of a sung note with 14 ms smoothing.
  **Auto Speech** follows the measured pitch with 80 ms smoothing. Both
  correct toward the nearest chromatic note at full strength. Pitch automation
  remains stored while Auto is active and takes effect on return to Manual.
- **Bypass** returns the delayed dry signal while tracking stays active.
  Resetting Pitch to zero preserves any accumulated phase displacement.
- The bottom-right button switches between light and dark appearances for
  the current editor. The project stores Pitch, Auto and Bypass.

## Timing and automation

The plug-in reports **256 samples of latency** (5.33 ms at 48 kHz). Its
adapter sends each completed block to the native engine and delivers the
result during the next 256 samples. The first block is silent. When driving
the plug-in directly, send 256 silent samples at the end to drain the queue.

The plug-in accepts 32-bit and 64-bit floating-point audio. Pitch automation
interpolates linearly in frequency ratio. Bypass changes at the specified
sample. Auto changes at the start of the next internal block if a switch
arrives mid-block.

**Small buffers can cause dropouts.** A 64-sample callback has only 1.33 ms
at 48 kHz. The callback that completes an internal block runs all 256 samples
of DSP. Start with a host buffer of 256 or 512 samples and check your session
under load. This preview can miss callback deadlines.

## Check a build

These commands run the SDK validator and a small host that compares the
loaded bundle against the C++ engine. The host checks automation, bypass,
state recall, timing and sample accuracy using generated input.

```sh
cmake --build build/vst3 --target validator ct_vst_host
bundle=build/vst3/VST3/Release/ConvTurnRT.vst3
build/vst3/bin/Release/validator -e "$bundle"
build/vst3/bin/Release/ct_vst_host "$bundle"
```

`peakError` compares the delayed output with the native reference.
`overHost` counts callbacks longer than the host buffer duration. A passing
sample comparison can still have a nonzero `overHost` count.

To check the two [bundled recordings](../examples/audio/ATTRIBUTION.md)
in memory, use a Python environment with NumPy and SciPy.

```sh
python plugins/vst3/check_voices.py build/vst3
```

## Credits

VST is a trademark of Steinberg Media Technologies GmbH. The plug-in and
preview app include the [SDK's MIT license](https://github.com/steinbergmedia/vst3sdk/blob/v3.8.1_build_84/LICENSE.txt)
in their resources alongside the [ConvTurn license](../LICENSE) and
[brand information](../TRADEMARKS.md).
