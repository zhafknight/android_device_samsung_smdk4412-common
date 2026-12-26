# SPDX-License-Identifier: Apache-2.0

# Graphics
PRODUCT_VENDOR_PROPERTIES += \
    debug.hwui.renderer=skiagl \
    debug.sf.treat_170m_as_sRGB=1 \
    ro.hardware.egl=mesa \
    ro.opengles.version=131072

# SoC
PRODUCT_VENDOR_PROPERTIES += \
    ro.soc.manufacturer=Samsung \
    ro.soc.model=Exynos4412
