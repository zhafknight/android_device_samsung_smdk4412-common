# SPDX-License-Identifier: Apache-2.0

# Blur
PRODUCT_PRODUCT_PROPERTIES += \
    persist.sys.sf.disable_blurs=1 \
    ro.launcher.blur.appLaunch=0 \
    ro.launcher.depth.overview=0 \
    ro.launcher.depth.widget=0

# Graphics
PRODUCT_VENDOR_PROPERTIES += \
    debug.hwui.renderer=skiagl \
    debug.sf.treat_170m_as_sRGB=1 \
    ro.hardware.egl=mesa \
    ro.opengles.version=131072

# HWC
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.hwc.drm.max_planes=3 \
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

# SoC
PRODUCT_VENDOR_PROPERTIES += \
    ro.soc.manufacturer=Samsung \
    ro.soc.model=Exynos4412
