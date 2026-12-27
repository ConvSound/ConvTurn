# ConvTurn RT · VST3 preview

Use a **mono track in a 48 kHz session**. At other positive sample rates,
the plug-in passes the dry signal through the same delay. Stereo buses are
unsupported.

![ConvTurn RT in Manual mode, raising the voice by one semitone](images/vst3.png)

## Build the plug-in

Build on the target OS with CMake 3.25 or later and Git. The macOS build
uses Apple Accelerate and an AppKit editor written in Objective-C++.
Windows and Linux use the portable C++20 backend and a
[VSTGUI editor](../plugins/vst3/editor/vstgui/Snapshots/0A8AAEE2205E4374B9DE919C5E771457_snapshot_2.0x.png).
Both editors use the same VST3 controller, parameter IDs and saved state.

| Target | Toolchain | Verification |
| --- | --- | --- |
| macOS 13+ | Apple Clang, macOS SDK, Ninja | Universal build (arm64 and x86_64), host checks on Apple Silicon |
| Windows x64 | Visual Studio 2022 with Desktop development with C++ | Native plug-in build and host testing pending |
| Linux x86_64 | GCC 13+, Ninja, pkg-config | Native plug-in build and host testing pending |

On Linux, the default editor requires a host that supports X11 embedding.
Install the [SDK development packages](https://steinbergmedia.github.io/vst3_dev_portal/pages/Getting+Started/How+to+setup+my+system.html#for-linux)
for X11, XCB, keyboard input, fonts, Cairo, GTKmm and SQLite. Even for X11,
VSTGUI checks for Wayland headers, protocols and `wayland-scanner` at build time
(`libwayland-dev`, `wayland-protocols` and `libwayland-bin` on Ubuntu).

From the repository root, fetch the [pinned Steinberg SDK](https://github.com/steinbergmedia/vst3sdk/tree/v3.8.1_build_84)
once. The helper verifies the SDK commit before fetching its submodules.

```sh
cmake -P plugins/vst3/fetch-sdk.cmake build/vst3/vst3sdk
```

For an existing SDK, skip the fetch and pass `-DCT_SDK=/path/to/vst3sdk`
at configure time. The macOS default and builds with host-provided controls
only (`-DCT_EDITOR=OFF`) need just `base`, `cmake`, `pluginterfaces` and
`public.sdk`. For the VSTGUI editor, also initialize `vstgui4` if missing
by running `git submodule update --init --depth 1 -- vstgui4` in the SDK
directory.

### macOS and Linux

Run the commands from the repository root. Keep `build` set to the directory
you want to load, preview and test.

```sh
build=build/vst3
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCT_PLUGIN=ON
cmake --build "$build" --target ConvTurnRT
```

macOS builds for the current architecture by default. To include both
Apple Silicon and Intel, add `'-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64'`
when configuring. The build signs the bundle ad hoc for local use.

To try the portable DSP and VSTGUI editor together on macOS, use a separate
build directory with the same SDK checkout.

```sh
build=build/vst3-portable
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCT_PLUGIN=ON \
  -DCT_PORTABLE=ON -DCT_SDK=build/vst3/vst3sdk
cmake --build "$build" --target ConvTurnRT
```

### Windows

```powershell
$build = "build/vst3"
cmake -S . -B "$build" -G "Visual Studio 17 2022" -A x64 -DCT_PLUGIN=ON
cmake --build "$build" --config Release --target ConvTurnRT
```

### Load the plug-in

The plug-in is at `VST3/Release/ConvTurnRT.vst3` inside the selected build
directory. Point the host at the build output or copy
the entire bundle to your VST3 folder, then rescan. Keep only one copy in
the host's search paths. Look for **ConvTurn RT** under **ConvSound**.

### Try the editor without a DAW on macOS

With the editor enabled (the default), the macOS preview app loads the
selected plug-in in a silent host. Keep the app beside its `VST3` folder.

```sh
cmake --build "$build" --target ct_editor_host
open "$build/ConvTurn Preview.app"
```

## Controls

The host exposes three automation parameters. **Pitch** sets the manual
shift, **Auto** selects Manual, Singing or Speech, and **Bypass** switches
to the delayed input.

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

Use Tab and Shift+Tab to move between controls. The AppKit editor exposes
individual controls to VoiceOver. With the VSTGUI editor, use the host's
parameter list for screen reader access to Pitch, Auto and Bypass.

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
cmake --build "$build" --config Release --target validator ct_vst_host
"$build/bin/Release/validator" -e "$build/VST3/Release/ConvTurnRT.vst3"
"$build/bin/Release/ct_vst_host" "$build/VST3/Release/ConvTurnRT.vst3"
```

In PowerShell, replace the last two commands with

```powershell
& "$build/bin/Release/validator.exe" -e "$build/VST3/Release/ConvTurnRT.vst3"
& "$build/bin/Release/ct_vst_host.exe" "$build/VST3/Release/ConvTurnRT.vst3"
```

`peakError` compares the delayed output with the native reference.
`overHost` counts callbacks longer than the host buffer duration. A passing
sample comparison can still have a nonzero `overHost` count.

To check the two [bundled recordings](../examples/audio/ATTRIBUTION.md)
in memory, use a Python environment with NumPy and SciPy.

```sh
python plugins/vst3/check_voices.py "$build"
```

## Credits

VST is a trademark of Steinberg Media Technologies GmbH. The plug-in and
preview app include the [SDK's MIT license](https://github.com/steinbergmedia/vst3sdk/blob/v3.8.1_build_84/LICENSE.txt)
in their resources alongside the [ConvTurn license](../LICENSE) and
[brand information](../TRADEMARKS.md).
The VSTGUI build also includes the [VSTGUI license](https://github.com/steinbergmedia/vstgui/blob/5db272256172557818b6158cf0bb2c4410bddb25/LICENSE)
and third-party notices.
