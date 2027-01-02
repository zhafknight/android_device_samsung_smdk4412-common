# SPDX-License-Identifier: Apache-2.0

SMDK4412_PATH := device/samsung/smdk4412-common
SMDK4412_FW := $(SMDK4412_PATH)/firmware

PRODUCT_SHIPPING_API_LEVEL := 33
PRODUCT_USE_DYNAMIC_PARTITIONS := false
TARGET_DISABLE_FASTBOOTD := true
PRODUCT_ENABLE_UFFD_GC := false
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

PRODUCT_SOONG_NAMESPACES += \
    $(SMDK4412_PATH) \
    external/v4l2_codec2 \
    hardware/google/interfaces \
    hardware/google/pixel/pixelstats \
    hardware/google/pixel/power-libperfmgr \
    hardware/google/pixel/usb \
    hardware/samsung

$(call soong_config_set,samsungVars,target_specific_header_path,$(SMDK4412_PATH)/include)

# Overlays
DEVICE_PACKAGE_OVERLAYS += $(SMDK4412_PATH)/overlay

PRODUCT_PACKAGES += \
    FrameworkResOverlay \
    SettingsOverlay

# Remove packages
PRODUCT_PACKAGES += \
    RemovePackages

# Include Go Package
PRODUCT_PACKAGES += \
    SystemUIGo

# Dexpreopt
PRODUCT_DEXPREOPT_SPEED_APPS += \
    Settings \
    SystemUIGo

# Graphics (Mesa Lima + GBM Allocator + DRM HWC3)
PRODUCT_PACKAGES += \
    com.android.hardware.graphics.allocator.gm \
    android.hardware.graphics.allocator-service.gm \
    com.android.hardware.graphics.composer.drm_hwcomposer_upstream \
    mesa3d \
    dri_gbm \
    libgbm_mesa \
    mapper.gm

$(call soong_config_set,gralloc_gbm_mesa,RELEASE_SM_OPEN_DECLARED_PASSTHROUGH_HAL,$(RELEASE_SM_OPEN_DECLARED_PASSTHROUGH_HAL))

# Webview GLES2 patches
PRODUCT_PACKAGES += \
    smdk4412_webview_gles2_h264

# SurfaceFlinger
PRODUCT_VENDOR_PROPERTIES += \
    ro.surface_flinger.enable_frame_rate_override=false \
    ro.surface_flinger.supports_background_blur=0 \
    ro.surface_flinger.use_context_priority=true \
    ro.surface_flinger.max_frame_buffer_acquired_buffers=3 \
    ro.surface_flinger.has_wide_color_display=false \
    ro.surface_flinger.running_without_sync_framework=false \
    ro.surface_flinger.has_HDR_display=false

# LiveDisplay
PRODUCT_PACKAGES += \
    vendor.lineage.livedisplay-service.samsung-exynos

# Media (V4L2 Codec2 for S5P-MFC v5.1)
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service-v4l2 \
    libc2plugin_store.vendor \
    android.hardware.media.c2-extended-seccomp_policy \
    mediaextractor.policy.vendor \
    mediaswcodec.policy.vendor

PRODUCT_COPY_FILES += \
    $(SMDK4412_PATH)/configs/media_codecs_c2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_c2.xml

# DRM
PRODUCT_PACKAGES += \
    android.hardware.drm@1.3.vendor \
    android.hardware.drm@1.3-service-lazy.widevine \
    libprotobuf-cpp-lite-wv391 \
    libwvhidl

# Audio (Mainline ALSA UCM + Legacy Effects)
PRODUCT_PACKAGES += \
    com.android.hardware.audio.exynos4 \
    android.hardware.audio.effect.service-aidl.legacy \
    alsa-ucm-conf-base \
    aosp_audio_effects.xml \
    libbundlewrapper \
    libreverbwrapper \
    libvisualizer \
    libdownmix \
    libldnhncr \
    libdynproc \
    libhapticgenerator

$(call soong_config_set_bool,frameworks_av,use_aosp_audio_effects_config,true)

# Stylus gestures
PRODUCT_PACKAGES += \
    com.lineageos.keyhandler

# Sensors
PRODUCT_PACKAGES += \
    com.android.hardware.sensors.mainline

# Vibrator
PRODUCT_PACKAGES += \
    com.android.hardware.vibrator.mainline

# Bluetooth
PRODUCT_PACKAGES += \
    android.hardware.bluetooth.prebuilt.xml \
    android.hardware.bluetooth-service.exynos4

# Wi-Fi
PRODUCT_PACKAGES += \
    android.hardware.wifi.prebuilt.xml \
    com.android.hardware.wpa_supplicant \
    efs_mac_loader

$(call soong_config_set,hostapd,platform_version,$(PLATFORM_VERSION))
$(call soong_config_set,wpa_supplicant,platform_version,$(PLATFORM_VERSION))

# USB
PRODUCT_PACKAGES += \
    android.hardware.usb-service.basic \
    com.android.hardware.usb.gadget.mainline

# Camera
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-service_32.lineage \
    camera.smdk4x12

# Health
PRODUCT_PACKAGES += \
    android.hardware.health-service.example \
    android.hardware.health-service.example_recovery

# Memtrack
PRODUCT_PACKAGES += \
    android.hardware.memtrack-service.example

# Power
PRODUCT_PACKAGES += \
    android.hardware.power-service.pixel-libperfmgr

PRODUCT_COPY_FILES += \
    $(SMDK4412_PATH)/configs/power/powerhint.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json

# Security
PRODUCT_PACKAGES += \
    android.hardware.security.keymint-service.nonsecure \
    com.android.hardware.gatekeeper.nonsecure

# Rootdir
PRODUCT_PACKAGES += \
    init.smdk4412.usb.rc \
    init.recovery.smdk4412.usb.rc \
    ueventd.smdk4412.rc

# Tools
PRODUCT_PACKAGES += \
    toolbox_vendor

PRODUCT_PACKAGES_DEBUG += \
    tinycap2 \
    tinymix2 \
    tinypcminfo2 \
    tinyplay2

# Firmware
PRODUCT_COPY_FILES += \
    $(SMDK4412_FW)/brcm/brcmfmac4334-sdio.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/brcm/brcmfmac4334-sdio.bin \
    $(SMDK4412_FW)/regulatory.db:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db \
    $(SMDK4412_FW)/regulatory.db.p7s:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db.p7s \
    $(SMDK4412_FW)/exynos4_fimc_is_fw.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/exynos4_fimc_is_fw.bin \
    $(SMDK4412_FW)/exynos4_s5k6a3_setfile.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/exynos4_s5k6a3_setfile.bin \
    $(SMDK4412_FW)/mobicore/07060000000000000000000000000000.tlbin:$(TARGET_COPY_OUT_VENDOR)/firmware/mobicore/07060000000000000000000000000000.tlbin \
    $(SMDK4412_FW)/s5p-mfc.fw:$(TARGET_COPY_OUT_VENDOR)/firmware/s5p-mfc.fw

# Permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.audio.output.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.audio.output.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash-autofocus.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml \
    frameworks/native/data/etc/android.hardware.location.gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.location.gps.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml

# Properties
include $(SMDK4412_PATH)/vendor_prop.mk
