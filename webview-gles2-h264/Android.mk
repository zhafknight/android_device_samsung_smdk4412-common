# SPDX-License-Identifier: Apache-2.0

LOCAL_PATH := $(call my-dir)

ifeq ($(TARGET_ARCH),arm)
include $(CLEAR_VARS)
LOCAL_MODULE := smdk4412_webview_gles2_h264
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_SUFFIX := $(COMMON_ANDROID_PACKAGE_SUFFIX)
LOCAL_PRODUCT_MODULE := true
LOCAL_CERTIFICATE := $(DEFAULT_SYSTEM_DEV_CERTIFICATE)
LOCAL_OVERRIDES_PACKAGES := webview
LOCAL_REQUIRED_MODULES := libwebviewchromium_loader libwebviewchromium_plat_support
LOCAL_OPTIONAL_USES_LIBRARIES := android.test.base androidx.window.extensions

_smdk4412_webview_input := external/chromium-webview/prebuilt/arm/webview.apk
_smdk4412_webview_patcher := $(HOST_OUT_EXECUTABLES)/smdk4412_patch_webview_gles2_h264
_smdk4412_webview_output := $(call intermediates-dir-for,APPS,$(LOCAL_MODULE),,COMMON)/gles2/webview.apk
$(_smdk4412_webview_output): PRIVATE_WEBVIEW_PATCHER := $(_smdk4412_webview_patcher)
$(_smdk4412_webview_output): $(_smdk4412_webview_input) $(_smdk4412_webview_patcher) $(LOCAL_PATH)/patch_webview_gles2_h264.py
	@mkdir -p $(dir $@)
	$(PRIVATE_WEBVIEW_PATCHER) $< $@

LOCAL_PREBUILT_MODULE_FILE := $(_smdk4412_webview_output)
include $(BUILD_PREBUILT)
endif
