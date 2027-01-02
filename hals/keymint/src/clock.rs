//
// Copyright (C) 2022 The Android Open Source Project
// SPDX-License-Identifier: Apache-2.0
//

//! Monotonic clock implementation based on `CLOCK_BOOTTIME` (matches Gatekeeper).

use kmr_common::crypto;

#[derive(Default)]
pub struct BootTimeClock;

impl BootTimeClock {
    pub fn new() -> Self {
        Self
    }
}

impl crypto::MonotonicClock for BootTimeClock {
    fn now(&self) -> crypto::MillisecondsSinceEpoch {
        let mut time = libc::timespec { tv_sec: 0, tv_nsec: 0 };
        // Safety: `time` is a valid stack-allocated `timespec`.
        let rc = unsafe {
            libc::clock_gettime(libc::CLOCK_BOOTTIME, &mut time as *mut libc::timespec)
        };
        if rc < 0 {
            log::warn!("clock_gettime(CLOCK_BOOTTIME) failed");
            return crypto::MillisecondsSinceEpoch(0);
        }
        let ms = (time.tv_sec as i64)
            .saturating_mul(1000)
            .saturating_add((time.tv_nsec as i64) / 1_000_000);
        crypto::MillisecondsSinceEpoch(ms)
    }
}
