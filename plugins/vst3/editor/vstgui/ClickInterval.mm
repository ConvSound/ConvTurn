// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/NSEvent.h>
#include <cmath>
#include <cstdint>

namespace ctplugin {
uint32_t doubleClickTimeMs() {
    return static_cast<uint32_t>(std::ceil(NSEvent.doubleClickInterval * 1000.));
}
} // namespace ctplugin
