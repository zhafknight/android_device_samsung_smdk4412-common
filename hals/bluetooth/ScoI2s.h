// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <android-base/properties.h>

namespace samsung::exynos4 {

inline bool HasVoiceModem() {
    return ::android::base::GetBoolProperty("vendor.audio.voice.modem", false);
}

inline unsigned int ScoI2sRate(bool wideband) {
    return wideband && !HasVoiceModem() ? 16000u : 8000u;
}

}  // namespace samsung::exynos4
