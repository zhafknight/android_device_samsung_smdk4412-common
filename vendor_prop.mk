# SPDX-License-Identifier: Apache-2.0

# ART
PRODUCT_PRODUCT_PROPERTIES += \
    dalvik.vm.background-dex2oat-cpu-set=0,1 \
    dalvik.vm.background-dex2oat-threads=2

# Audio
PRODUCT_VENDOR_PROPERTIES += \
    vendor.audio.mainline.card.p4note.bits=16 \
    vendor.audio.mainline.card.p4note.rates=44100,48000 \
    vendor.audio.mainline.hdmi.passthrough=false

# Blur
PRODUCT_PRODUCT_PROPERTIES += \
    persist.sys.sf.disable_blurs=1 \
    ro.launcher.blur.appLaunch=0 \
    ro.launcher.depth.overview=0 \
    ro.launcher.depth.widget=0

# Camera
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.camera=smdk4x12

# Charger
PRODUCT_PRODUCT_PROPERTIES += \
    ro.charger.enable_suspend=true

# Codec2
PRODUCT_VENDOR_PROPERTIES += \
    debug.dav1d.numthreads=4 \
    debug.stagefright.c2-poolmask=0xf50000 \
    debug.stagefright.c2inputsurface=-1 \
    media.c2.hal.selection=aidl \
    ro.vendor.v4l2_codec2.decode_concurrent_instances=4 \
    ro.vendor.v4l2_codec2.decoder.supported.h263=true \
    ro.vendor.v4l2_codec2.decoder.supported.h264=true \
    ro.vendor.v4l2_codec2.decoder.supported.mpeg4=true \
    ro.vendor.v4l2_codec2.encode_concurrent_instances=4 \
    ro.vendor.v4l2_codec2.encoder.supported.h264=true

# Graphics
PRODUCT_VENDOR_PROPERTIES += \
    debug.hwui.renderer=skiagl \
    debug.sf.treat_170m_as_sRGB=1 \
    ro.hardware.egl=mesa \
    ro.opengles.version=131072

# HWC
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.hwc.drm.max_planes=4 \
    ro.vendor.hwc.drm.min_layer_width=128 \
    ro.vendor.hwc.drm.video_status=/sys/devices/platform/soc/13400000.codec/power/runtime_status \
    vendor.hwc.drm.max_line_layers=2 \
    vendor.hwc.drm.scale_with_gpu=1 \
    vendor.hwc.drm.video_converter=/dev/video4

# Logging
PRODUCT_VENDOR_PROPERTIES += \
    log.tag.drmhwc=W \
    log.tag.libgralloc_gm=W \
    log.tag.mapper.gm=W

# Memory
PRODUCT_SYSTEM_PROPERTIES += \
    sys.use_memfd=true

# SoC
PRODUCT_VENDOR_PROPERTIES += \
    ro.soc.manufacturer=Samsung \
    ro.soc.model=Exynos4412

# Services
PRODUCT_PRODUCT_PROPERTIES += \
    ro.config.max_starting_bg=4

# Storage
PRODUCT_VENDOR_PROPERTIES += \
    ro.crypto.volume.metadata.encryption=adiantum

# USB
ifeq ($(TARGET_BUILD_VARIANT),userdebug)
PRODUCT_PRODUCT_PROPERTIES += \
    ro.adb.secure=0 \
    ro.debuggable=1 \
    persist.service.adb.enable=1 \
    persist.sys.usb.config=adb
endif
