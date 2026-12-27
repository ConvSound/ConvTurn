// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Read and write raw mono 48 kHz float32 samples. No WAV headers.
#include <convturn/Engine.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main() {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
#endif
    convturn::Engine voice;
    const double ratio = std::exp2(1.0 / 12.0);
    std::array<float, convturn::blockSize> pcm;
    std::array<double, convturn::blockSize> block;
    while (const auto count = std::fread(pcm.data(), sizeof(float), pcm.size(), stdin)) {
        std::copy_n(pcm.begin(), count, block.begin());
        std::fill(block.begin() + count, block.end(), 0.0);
        if (!voice.process(block.data(), block.data(), ratio)) return 1;
        std::copy_n(block.begin(), count, pcm.begin());
        if (std::fwrite(pcm.data(), sizeof(float), count, stdout) != count) return 1;
    }
    return std::ferror(stdin) || std::fflush(stdout) != 0;
}
