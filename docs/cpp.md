# Embedding ConvTurn in C++

The native processor consumes one 256-sample block of mono audio at 48 kHz.
It builds as a static library with a C++20 compiler and CMake 3.25 or later.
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
`find_package(ConvTurn 0.9 CONFIG REQUIRED)` in place of `add_subdirectory`.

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
    convturn::Engine voice{convturn::AutoSettings{
        .tonic = 0, .scale = convturn::Scale::Major, .strength = 0.7, .retuneMs = 40.0
    }};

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
- Singing and Speech ignore the ratio. Auto settings remain fixed for the
  instance. Set the tonic from 0 (C) through 11 (B). The scales are
  `Chromatic`, `Major` and natural `Minor`. Strength runs from 0 to 1.
  Omit `retuneMs` for 14 ms in Singing or 80 ms in Speech. Zero disables
  smoothing. Invalid settings throw `std::invalid_argument` during construction.
- A change of mode resets the note controller and keeps the displacement
  history. Unity holds the existing displacement. Bypass returns the input
  while the processor continues to track and render. A sudden bypass change
  can be audible.
- Call `voice.reset()` for a new take or after a seek. Reset keeps the
  settings. Complete a short final block with zeros and keep only the
  samples corresponding to the original input.
- Invalid pointers, nonfinite samples, magnitudes above 1e12 or invalid
  manual ratios make `process` return false without consuming the block.
  The output is cleared when available. An internal nonfinite result clears
  the output and resets the stream.

The output corresponds to the current block. A host delivering smaller chunks
must collect 256 samples for a call and queue the result for playback.
See the [VST3 adapter](vst3.md) for one such arrangement.
