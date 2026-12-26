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

# Rootdir
PRODUCT_PACKAGES += \
    init.smdk4412.usb.rc \
    init.recovery.smdk4412.usb.rc \
    ueventd.smdk4412.rc

# Properties
include $(SMDK4412_PATH)/vendor_prop.mk
