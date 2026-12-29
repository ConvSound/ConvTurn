// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "transfer.hpp"
namespace convturn {
struct RowRequests {
    virtual ~RowRequests() = default;
    virtual void prepare(Frame&, Transfer&) noexcept = 0;
    virtual void apply(Frame&, Transfer&, int first, int stop) noexcept = 0;
};
std::unique_ptr<RowRequests> makeRowRequests();
} // namespace convturn
