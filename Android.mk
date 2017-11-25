# SPDX-License-Identifier: Apache-2.0

LOCAL_PATH := $(call my-dir)

ifeq ($(TARGET_BOARD_PLATFORM),exynos4)
include $(call all-makefiles-under,$(LOCAL_PATH))
endif
