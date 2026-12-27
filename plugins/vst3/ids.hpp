// Copyright (C) 2026 Zeng Cheng
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/vst/vsttypes.h"

namespace ctplugin {
inline const Steinberg::FUID processorId(0x0A8AAEE2, 0x205E4374, 0xB9DE919C, 0x5E771457);
inline const Steinberg::FUID controllerId(0xCC23CFE2, 0xF7904990, 0xA5673065, 0x59AE4B72);
enum ParameterId : Steinberg::Vst::ParamID { Pitch = 0, Auto = 1, Bypass = 2, count = 3 };
} // namespace ctplugin
