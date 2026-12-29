# Embedding ConvTurn in C++

The C++20 engine builds as a static library with CMake 3.25 or later.
Each `convturn::Engine` consumes one 256-sample block of mono audio at 48 kHz.
The [VST3 plug-in](vst3.md) handles host sample rates, channel layouts and
variable buffer sizes around this core.

On macOS, the engine uses Apple Accelerate for transforms, convolution and
vector math. Windows and Linux use standard C++20. To use the portable
implementation on macOS, configure a separate build with `-DCT_PORTABLE=ON`.
Both backends prepare transforms and scratch buffers when you construct
the engine.
The public interface is [convturn/Engine.hpp](../cpp/include/convturn/Engine.hpp).

## Link the engine

With ConvTurn checked out as a subdirectory of a CMake project, link the
target directly. It supplies the include directory and language standard.
The plug-in, examples and tests are off by default.

```cmake
add_subdirectory(ConvTurn)
target_link_libraries(my_app PRIVATE ConvTurn::convturn)
```

Alternatively, build from the ConvTurn root and install into a local prefix.

```sh
cmake -S . -B build/core -DCMAKE_BUILD_TYPE=Release -DCT_EXAMPLES=ON
cmake --build build/core --config Release
cmake --install build/core --config Release --prefix build/prefix
```

Pass that prefix to the consuming project via `CMAKE_PREFIX_PATH`, and use
`find_package(ConvTurn 1.0 CONFIG REQUIRED)` in place of `add_subdirectory`.

The [streaming example](../examples/cpp/stream.cpp) reads raw little-endian
float32 audio, shifts it by one semitone and writes the original sample
count. Feed it mono audio at 48 kHz without a WAV header.

```sh
build/core/ct_stream < input.f32 > shifted.f32
```

With Visual Studio, run `build\core\Release\ct_stream.exe` in Command
Prompt for binary redirection. Use a toolchain file at configure time to
cross-compile the library. The build never executes a target binary.

## Process blocks

Construct one engine per voice before entering the audio callback. Serialize
all calls on the instance. The input and output may share a buffer. The engine
does not clip or normalize samples.

```cpp
#include <convturn/Engine.hpp>
#include <cmath>

struct VocalTrack {
    convturn::AutoSettings settings{
        .tonic = 0, .scale = convturn::Scale::Major, .strength = 0.7,
        .singingRetuneMs = 40.0, .speechRetuneMs = 80.0
    };
    convturn::Engine voice{settings};

    bool changeKey(int tonic) {
        auto next = settings;
        next.tonic = tonic;
        if (!voice.setAutoSettings(next)) return false;
        settings = next;
        return true;
    }

    bool shift(const double* input, double* output) {
        return voice.process(input, output, std::exp2(1.0 / 12.0));
    }

    bool follow(const double* input, double* output, const double* ratios) {
        return voice.process(input, output, ratios);
    }

    bool tune(const double* input, double* output, bool bypass) {
        return voice.process(input, output, 1.0, convturn::Mode::Singing, bypass);
    }
};
```

- Each audio pointer addresses 256 doubles. In Manual mode, supply either
  one ratio or 256 doubles in the inclusive range 0.8–1.2. Use double
  precision at the endpoints. A float32 value of 1.2 rounds slightly above
  the upper limit when promoted to double.
- Singing and Speech ignore the ratio. Both use the same tonic (0 for C
  through 11 for B), scale (`Chromatic`, `Major` or natural `Minor`) and
  strength (0 to 1). Chromatic permits all twelve notes in every key.
  Strength 0 selects the dry input and keeps tracking. Entering or leaving
  zero-strength Auto blends the dry and processed signals over the first
  `autoTransitionSamples` (96 samples, 2 ms) of that block. Sample 0 uses
  the previous route. From sample 95 the output uses the new route exactly.
  A stream that starts or resets at zero strength is dry from sample 0.
- A change of mode resets the note controller and keeps the displacement
  history. Unity holds the existing displacement. Bypass returns the input
  while the processor continues to track and render. A sudden bypass change
  can be audible.
- Call `voice.reset()` for a new take or after a seek. Reset keeps the
  settings. Complete a short final block with zeros and keep only the
  samples corresponding to the original input.
- `process` returns false for a null input or output, an invalid mode,
  nonfinite input samples or magnitudes above 1e12. Manual mode also
  rejects a null ratio buffer or any ratio outside the allowed range.
  In these cases the engine clears the output when available and leaves
  the stream unchanged. An internal nonfinite result clears the output
  and resets the stream.

The output corresponds to the current block. When calling `Engine::process`
from a host with smaller buffers, collect 256 input samples and queue the
result for playback. For stereo, use one engine per channel and keep both
on the same sample clock. The [VST3 adapter](vst3.md#timing-and-automation)
can spread synthesis across callbacks while delivering the same interval.

## Change Auto while streaming

Call `setAutoSettings` **between** calls to `process` on the same thread.
It replaces the complete configuration for the next 256 samples. Keep a
copy if you want to edit a single field. Serialize updates from the UI
through your host's normal automation path. The setter is `noexcept` and
uses precomputed note tables. It needs no allocation, lock or stream reset.

Set `singingRetuneMs` and `speechRetuneMs` independently. An omitted time
inherits the existing shared `retuneMs` setting, then falls back to 14 ms
for Singing or 80 ms for Speech. Times must be finite and nonnegative.
Zero disables exponential smoothing. Singing still estimates a note center
and handles glides, and Speech still follows the measured pitch. The C++
API accepts fractional milliseconds and times above the plug-in's 200 ms cap.

Positive Strength changes use the normal Retune response. During a Singing
handoff between adjacent notes, lowering Strength also reduces the old
correction held by the glide limiter. This keeps the stored offset within
the scale of the new limit. The zero-strength blend can briefly attenuate
signals that have drifted out of phase. It adds no delay and does not
change the separate bypass path.

Changing key or scale releases a target that is no longer allowed, including
its held correction. A legal target keeps its hysteresis. The pitch reader,
Singing observations and displacement history survive parameter changes.
Invalid settings throw `std::invalid_argument` at construction. A live update
returns `false` and leaves the previous configuration intact.

The two optional time fields extend `AutoSettings`. Recompile C++ clients
with the matching header and static library.
