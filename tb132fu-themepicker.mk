# Copyright (C) 2026
# SPDX-License-Identifier: Apache-2.0

ifeq ($(WITH_GMS),true)

# Keep the pinned Pixel Tablet wallpaper and customization composition. R6-dev09
# proved the product had never declared android.software.live_wallpaper, which
# confounded the earlier Living Universe module-status test. Retain the exact
# Google-presigned delivery package for the controlled dev10 qualification; do
# not spoof identity, modify it, or substitute an unrelated APK.
include vendor/pixel/themepicker/common/common-vendor.mk
PRODUCT_PACKAGES += PixelLiveWallpaperPrebuilt-26000013

# Overlay
PRODUCT_PACKAGES += \
    FrameworkOverlayThemePicker \
    PixelLauncherOverlayThemePicker \
    SettingsOverlayThemePicker \
    SystemUIOverlayThemePicker

# Tensorflow
PRODUCT_PACKAGES += \
    libtensorflowlite_jni \
    MagicPortraitSymLink

# Config
PRODUCT_COPY_FILES += \
    vendor/pixel/themepicker/prebuilt/etc/hiddenapi-package-whitelist-themepicker.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/google-hiddenapi-package-whitelist.xml \
    vendor/pixel/themepicker/prebuilt/etc/preinstalled-packages-product-themepicker.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/google-preinstalled-packages-product-themepicker.xml \
    vendor/pixel/themepicker/prebuilt/etc/sysconfig-themepicker.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/sysconfig-themepicker.xml \
    vendor/pixel/themepicker/prebuilt/etc/privapp-permissions-themepicker-se.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/sysconfig/google-privapp-permissions-themepicker-se.xml

endif
