// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
// Offline companion to compare.py. Read one row of audio, ratios and a bypass flag.
#include <convturn/Engine.hpp>
#include <array>
#include <cstdio>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <cstdlib>

int main(int argc, char** argv) {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
#endif
    using namespace convturn;
    if (argc != 6) return 2;
    const auto mode = static_cast<Mode>(std::atoi(argv[1]));
    AutoSettings settings{.tonic = std::atoi(argv[2]),
                          .scale = static_cast<Scale>(std::atoi(argv[3])),
                          .strength = std::atof(argv[4])};
    if (const double time = std::atof(argv[5]); time >= 0) settings.retuneMs = time;
    Engine voice(settings);
    std::array<double, blockSize * 2 + 1> row;
    std::array<double, blockSize> out;
    while (const auto n = std::fread(row.data(), sizeof(double), row.size(), stdin)) {
        if (n != row.size() ||
            !voice.process(row.data(), out.data(), row.data() + blockSize, mode, row.back() != 0.0))
            return 3;
        if (std::fwrite(out.data(), sizeof(double), out.size(), stdout) != out.size()) return 4;
    }
    return std::ferror(stdin) || std::fflush(stdout) != 0;
}
