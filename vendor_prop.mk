# SPDX-License-Identifier: Apache-2.0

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
    vendor.hwc.drm.max_line_layers=2 \
    vendor.hwc.drm.scale_with_gpu=1

# SoC
PRODUCT_VENDOR_PROPERTIES += \
    ro.soc.manufacturer=Samsung \
    ro.soc.model=Exynos4412
