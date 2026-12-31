// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Companion to examples/render.py. Pipe mono 44.1 kHz float32 in host byte order.
#include <convturn/Stream.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <string_view>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fputs("Usage: ct_render plus1|auto|major|curve FRAME_COUNT\n", stderr);
        return 1;
    }
    constexpr int rate = 44100;
    constexpr int delay = convturn::latencySamples(rate);
    int frames = 0;
    const std::string_view count(argv[2]);
    const auto end = count.data() + count.size();
    const auto parsed = std::from_chars(count.data(), end, frames);
    if (parsed.ec != std::errc{} || parsed.ptr != end || frames < 2 ||
        frames > std::numeric_limits<int>::max() - delay)
        return 1;

    const std::string_view setting(argv[1]);
    convturn::StreamControl control;
    if (setting == "plus1") {
        control.ratio = std::exp2(1.0 / 12.0);
    } else if (setting == "auto" || setting == "major") {
        control.mode = convturn::Mode::Singing;
        control.tuning.tonic = 0;
        control.tuning.scale = setting == "major" ? convturn::Scale::Major : convturn::Scale::Chromatic;
        control.tuning.strength = setting == "major" ? 0.7 : 1.0;
        control.tuning.retuneMs = setting == "major" ? 40.0 : 14.0;
    } else if (setting != "curve") {
        return 1;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
#endif

    convturn::Stream stream(rate, 1);
    std::array<float, 4096> block;
    for (int start = 0; start < frames + delay;) {
        const int size = std::min<int>(block.size(), frames + delay - start);
        const auto input = static_cast<std::size_t>(std::clamp(frames - start, 0, size));
        if (std::fread(block.data(), sizeof(float), input, stdin) != input) return 2;
        // The curve follows the input clock. Flush the tail at unison.
        stream.beginBlock(size);
        for (int j = 0; j < size; ++j) {
            const int n = start + j;
            if (setting == "curve") {
                const double phase = static_cast<double>(n) / (frames - 1);
                const double st = 2.0 * std::sin(2.0 * std::numbers::pi * phase);
                control.ratio = n < frames - 1 ? std::exp2(st / 12.0) : 1.0;
            }
            double sample = n < frames ? block[j] : 0.0;
            if (!stream.push(&sample, control)) return 3;
            block[j] = static_cast<float>(sample);
        }
        const int skip = std::clamp(delay - start, 0, size);
        const auto output = static_cast<std::size_t>(size - skip);
        if (std::fwrite(block.data() + skip, sizeof(float), output, stdout) != output) return 4;
        start += size;
    }
    return std::fgetc(stdin) != EOF || std::ferror(stdin) || std::fflush(stdout) != 0;
}
