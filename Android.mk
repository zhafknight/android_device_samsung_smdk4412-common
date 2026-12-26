# SPDX-License-Identifier: Apache-2.0

LOCAL_PATH := $(call my-dir)

ifeq ($(TARGET_BOARD_PLATFORM),exynos4)
include $(LOCAL_PATH)/webview-gles2-h264/Android.mk
endif
