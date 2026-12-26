/*
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/ir/ConsumerIrFreqRange.h>
#include <vector>

using aidl::android::hardware::ir::ConsumerIrFreqRange;

#define IR_PATH "/sys/class/rc/rc0/device/ir_send"
#define MS_IR_SIGNAL

static const std::vector<ConsumerIrFreqRange> consumerirFreqs = {
        {20000, 60000},
};
