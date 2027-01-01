# ConvTurn RT · VST3 plug-in

Use a **mono or stereo track** in a **44.1, 48, 88.2 or 96 kHz** session.
Start with a host buffer of **256 samples at 44.1 or 48 kHz** or **512 at
88.2 or 96 kHz**. For a shorter monitoring delay, try a smaller buffer
and check for dropouts with the rest of your session playing.

![Auto Singing in C major with 40 ms Retune and 70% Strength](images/vst3.png)

## Installation

Choose your system on the [release page](https://github.com/ConvSound/ConvTurn/releases/tag/v1.0.0).
Quit your DAW and unzip the download. Find `ConvTurnRT.vst3` beside
`README.txt` and copy the entire folder to the location below. Create the
destination folder if needed.

| System | VST3 folder |
| --- | --- |
| macOS 13+ · Apple silicon and Intel | `~/Library/Audio/Plug-Ins/VST3/` |
| Windows x64 | `C:\Program Files\Common Files\VST3\` |
| Linux x86_64 · X11 | `~/.vst3/` |

Start your DAW and rescan VST3 plug-ins. Look for **ConvTurn RT** under
**ConvSound**. If it is missing, check that the host scans the destination
and that the installed folder contains `Contents`. Keep only one copy in
the host's search paths.

- **macOS** — The bundle is ad hoc signed and has not been notarized by Apple.
- **Windows** — The x64 plug-in is unsigned. Install the outer `ConvTurnRT.vst3`
  folder. The file of the same name inside `Contents\x86_64-win\` needs the
  rest of the bundle.
  The separate `Build` folder is only for [rebuilding the plug-in](#windows).
  If your host scans per-user plug-ins, you can also install to
  `%LOCALAPPDATA%\Programs\Common\VST3\`.
- **Linux** — The download targets Ubuntu 24.04 and compatible systems.
  It requires glibc 2.38 or newer, libstdc++ providing `GLIBCXX_3.4.32`
  and the runtime libraries listed in `README.txt`. If scanning fails, run
  `ldd -r ConvTurnRT.vst3/Contents/x86_64-linux/ConvTurnRT.so` from the
  extracted directory and check for missing libraries or symbols.

If the Linux plug-in loads but its editor does not open, check that the
host supports X11 embedding and provides a VST3 event loop (`IRunLoop`).
The release build cannot embed a native Wayland view. You can also use
the host's parameter list if available.

## First listen

1. Insert **ConvTurn RT** on a solo vocal track and start playback.
   The default is **Manual** at **0 st**. Press **+** once to
   raise the voice by one semitone.
2. Click **Bypass** to hear the original, then **Activate** to switch back.
3. Select **Auto Singing** and leave **Scale** on **Chromatic**. Listen to
   a sustained vowel and the change to the next note. Lower **Strength**
   for a lighter touch or increase **Retune** for a slower correction.

To try the settings shown above, set **Key** to C and **Scale** to Major.
Enter `40` in the Retune readout and drag Strength to 70%.

## Track setup

Match the input and output layout. Use mono in and out for a mono source,
or stereo in and out for a stereo recording of one voice. The plug-in
processes left and right independently with the same parameter settings.
A silent channel stays silent. Identical channels get identical results.

The editor footer shows the session rate, channel layout and reported
latency when the host connects the processor and editor. Until then, it
lists the supported rates and layouts.

For vocals recorded with two microphones or with stereo effects, the two
pitch trackers can make different decisions and change the stereo image.
For a centered vocal with stereo ambience, insert ConvTurn RT before the
reverb or delay. Overlapping vocal parts can confuse the pitch tracker.

## Controls

Use **Manual** to transpose a voice. For automatic tuning, select
**Auto Singing** to follow the center of a sung note or **Auto Speech** to follow
the measured pitch. The large dial switches between Pitch and the active
mode's Retune time. Switching modes preserves all three values.

| ID | Host parameter | Range or choices | Default |
| --- | --- | --- | --- |
| 0 | Pitch | 0.8× to 1.2×, displayed as −3.86 to +3.16 st | 0 st |
| 1 | Auto | Manual, Singing, Speech | Manual |
| 2 | Bypass | Off, On | Off |
| 3 | Singing Retune | 0–200 ms in 1 ms steps | 14 ms |
| 4 | Speech Retune | 0–200 ms in 1 ms steps | 80 ms |
| 5 | Key | C through B in semitone steps | C |
| 6 | Scale | Chromatic, Major, Natural minor | Chromatic |
| 7 | Strength | 0–100% in 1% steps | 100% |

You can automate all eight parameters. Both Auto modes share Key, Scale
and Strength. You can set them in Manual without affecting the pitch shift.

- **Retune** controls how quickly the voice moves toward the target note.
  At 0 ms, correction follows the target without smoothing. Auto Singing
  still takes glides and vibrato into account.
- **Key** sets the root note for **Major** and **Natural minor**.
  **Chromatic** uses all twelve notes, so changing Key has no effect.
  If a change of key or scale rules out the current target, Auto chooses
  a new one even during a held note.
- **Strength** controls how far the pitch moves toward the target.
  At 50%, a steady note 20 cents flat moves about 10 cents closer to
  the target. At 0%, you hear the original while pitch tracking continues.
- **Bypass** lets you compare the processed voice with the original in
  any mode. Both stay aligned in time.

### Using the editor

Drag the dial vertically. Hold Shift while dragging for finer control.
The − and + buttons step by a semitone or a millisecond. Double-click the
dial or choose Reset to restore its current parameter's default. Click the
readout to type a value, then press Return to apply or Esc to cancel.

Drag Strength to adjust it immediately. Double-click the track to reset
to 100%. A single click sets the position after the double-click interval.
Changing Strength from the host or leaving the editor cancels a pending click.

The button in the lower right switches between light and dark themes.

Use Tab and Shift+Tab to move between controls. Arrow keys step through
modes, keys and scales. On the dial they adjust Pitch by 0.01 st or Retune
by 1 ms. On Strength they adjust by 1%. Hold Shift with the arrows for
1 st, 10 ms or 10%. Home resets the dial. On Strength, Home and End select
0% and 100%. The AppKit editor exposes individual accessibility controls.
For screen reader access with VSTGUI, use the host's parameter list.

## Timing and automation

The plug-in accepts 32-bit and 64-bit floating-point audio. It reports the
following latency to the host for both mono and stereo. Changing the host
buffer size does not change these values.

| Session rate | Latency in samples | Latency in ms | Maximum drain in samples |
| --- | ---: | ---: | ---: |
| 44.1 kHz | 364 | 8.25 | 503 |
| 48 kHz | 256 | 5.33 | 268 |
| 88.2 kHz | 706 | 8.00 | 963 |
| 96 kHz | 768 | 8.00 | 1,048 |

For a custom host, use `getLatencySamples()` to align the output. At the
end of the input, send up to `getTailSamples()` silent samples to collect
the remaining output. This count already includes the latency. Unsupported
positive sample rates pass delayed dry audio with a 256-sample delay.

### Processing and buffer size

Each channel runs at 48 kHz in blocks of 256 samples. The plug-in can
spread synthesis across callbacks as the host requests more output.
Small buffers leave less time for each callback. For example, 128 samples
allow 2.67 ms at 48 kHz and 1.33 ms at 96 kHz. If you hear dropouts,
increase the buffer size, especially on stereo tracks or at high rates.

At 48 kHz the plug-in skips sample rate conversion. At the other supported
rates it resamples the input for analysis, then converts only the difference
between processed and unprocessed audio back to the session rate. It adds
that correction to the delayed original. This preserves the input bandwidth,
so high frequencies outside the correction band can remain at their original
pitch.

### Automation

- **Pitch** interpolates linearly in frequency ratio between host automation
  points. To draw an abrupt step, place points on adjacent samples.
- **Bypass** selects the delayed dry input at the specified host sample.
  Normalized values of 0.5 and above turn bypass on. Tracking and synthesis
  continue, so releasing bypass uses the current processing state.
- **Auto, both Retune times, Key, Scale and Strength** take effect together
  at the first sample of an internal block. At 48 kHz, a point at sample 256
  applies to the block starting at 256. A point at 257 first applies at 512.
  Splitting a block across host buffers preserves this timing. A parameter
  flush without audio updates stored values without advancing the sample clock.

At 44.1, 88.2 and 96 kHz, the return filter shifts the center of a Pitch
change about 1.3–1.5 ms later relative to the delayed audio. This keeps the
start of the change from preceding its automation point. Block-based controls
can also wait for the next internal block. Bypass follows the host clock
directly.

If playback starts in Auto with Strength at 0%, you hear the original
after the reported latency until you raise Strength or switch to Manual.
During playback, entering or leaving this dry state introduces a short
crossfade (96 samples at 48 kHz, or 2 ms). At other rates the return
filter can extend the transition. The level can dip briefly if the two
signals are out of phase. Bypass switches directly.

## Build the plug-in

For a native build, use CMake 3.25 or later and Git on the target OS.
The macOS build uses Apple Accelerate and an AppKit editor written in Objective-C++.
Windows and Linux use the portable C++20 backend and a
[VSTGUI editor](../plugins/vst3/editor/vstgui/Snapshots/0A8AAEE2205E4374B9DE919C5E771457_snapshot_2.0x.png).
Both editors use the same VST3 controller, parameter IDs and saved state.

| Target | Toolchain |
| --- | --- |
| macOS 13+ | Apple Clang, macOS SDK, Ninja |
| Windows x64 | Visual Studio 2022 with Desktop development with C++ |
| Linux x86_64 | GCC 13+, Ninja, pkg-config |

On Linux, install the [SDK development packages](https://steinbergmedia.github.io/vst3_dev_portal/pages/Getting+Started/How+to+setup+my+system.html#for-linux)
for X11, XCB, xkbcommon, fonts, Cairo, Pango, GTKmm, atkmm and SQLite. Even for X11,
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

The Windows x64 release was cross-compiled on macOS with Zig 0.14.1.
To reproduce it, use `ConvTurn-1.0.0-source.zip` and follow `Build/BUILD.md`
in the Windows ZIP. That recipe covers the SDK patch, `moduleinfo.json`,
runtime notices and tests for `windows-out/ConvTurnRT.vst3`.

For a native Visual Studio 2022 build, fetch the SDK as described above,
then run these commands in PowerShell from the repository root.

```powershell
$build = "build/vst3"
cmake -S . -B "$build" -G "Visual Studio 17 2022" -A x64 -DCT_PLUGIN=ON
cmake --build "$build" --config Release --target ConvTurnRT
```

### Load the plug-in

Native builds place the plug-in at `VST3/Release/ConvTurnRT.vst3` inside
the selected build directory. Point the host there or follow the
[installation steps](#installation) above.

### Try the editor without a DAW on macOS

With the editor enabled (the default), the macOS preview app loads the
selected plug-in in a silent host. Keep the app beside its `VST3` folder.

```sh
cmake --build "$build" --target ct_editor_host
open "$build/ConvTurn Preview.app"
```

## Check a build

These commands run the SDK validator and a small host that compares the
loaded bundle against the C++ engine at 48 kHz. Run the host again with
`--stream` to check both channel layouts at all four session rates,
including in-place processing, bypass and the end of the stream.

```sh
cmake --build "$build" --config Release --target validator ct_vst_host
"$build/bin/Release/validator" -e "$build/VST3/Release/ConvTurnRT.vst3"
"$build/bin/Release/ct_vst_host" "$build/VST3/Release/ConvTurnRT.vst3"
"$build/bin/Release/ct_vst_host" "$build/VST3/Release/ConvTurnRT.vst3" --stream
```

In PowerShell, replace the last three commands with

```powershell
& "$build/bin/Release/validator.exe" -e "$build/VST3/Release/ConvTurnRT.vst3"
& "$build/bin/Release/ct_vst_host.exe" "$build/VST3/Release/ConvTurnRT.vst3"
& "$build/bin/Release/ct_vst_host.exe" "$build/VST3/Release/ConvTurnRT.vst3" --stream
```

`peakError` compares the delayed output with the native reference.
`overHost` counts callbacks longer than the host buffer duration. A passing
sample comparison can still have a nonzero `overHost` count.

To check the two [bundled recordings](../examples/audio/ATTRIBUTION.md)
in memory, use a Python environment with NumPy and SciPy.

```sh
python plugins/vst3/check_voices.py "$build"
python plugins/vst3/check_voices.py "$build" --mode speech
```

On macOS, run the allocation probe and the silent editor checks from a
logged-in desktop session. The editor host exercises pointer and keyboard
gestures, host automation, parameter recall and audio processing. Its last
argument names a directory for PNG captures.

```sh
cmake --build "$build" --target ct_editor_host
plugin="$build/VST3/Release/ConvTurnRT.vst3"
preview="$build/ConvTurn Preview.app/Contents/MacOS/ConvTurn Preview"
"$build/bin/Release/ct_vst_host" "$plugin" --audit
"$preview" "$plugin" "$build/captures"
"$preview" "$plugin" --write-state "$build/controls.state"
"$preview" "$plugin" --read-state "$build/controls.state"
```

To check that AppKit and VSTGUI recall the same settings, write the
state file with one editor and read it with the other.

## Credits

VST is a trademark of Steinberg Media Technologies GmbH. The plug-in and
preview app include the [SDK's MIT license](https://github.com/steinbergmedia/vst3sdk/blob/v3.8.1_build_84/LICENSE.txt)
in their resources alongside the [ConvTurn license](../LICENSE) and
[brand information](../TRADEMARKS.md).
The VSTGUI build also includes the [VSTGUI license](https://github.com/steinbergmedia/vstgui/blob/5db272256172557818b6158cf0bb2c4410bddb25/LICENSE)
and third-party notices.
