# Copyright (C) 2026
# SPDX-License-Identifier: Apache-2.0

# Require an explicit composition for every TB132FU product configuration.
# Silently defaulting to AOSP lets an accidental raw `m` invocation restage a
# previously GApps-enabled output tree without its Google/Pixel packages.
# The canonical wrapper exports both variables; direct builds must make the
# same deliberate choice.
ifeq ($(TB132FU_BUILD_MODE),gapps)
ifneq ($(WITH_GAPPS),true)
$(error TB132FU_BUILD_MODE=gapps requires WITH_GAPPS=true)
endif
else ifeq ($(TB132FU_BUILD_MODE),aosp)
ifneq ($(WITH_GAPPS),false)
$(error TB132FU_BUILD_MODE=aosp requires WITH_GAPPS=false)
endif
else
$(error TB132FU_BUILD_MODE must be exactly gapps or aosp; use build-tb132fu-a17.sh)
endif

# WITH_GMS mirrors the convention used by the selected Android 17 Google/Pixel
# package source.

ifeq ($(WITH_GAPPS),true)
WITH_GMS := true
TARGET_IS_TABLET := true
WITH_GMS_COMMS_SUITE := false
WITH_GMS_AICORE := false
TARGET_DOES_NOT_SUPPORT_GOOGLE_BATTERY := true
TB132FU_GMS_APK_DIRECT := true

ifeq ($(wildcard vendor/pixel/gms/products/gms.mk),)
$(error WITH_GAPPS=true requires the pinned Android 17 vendor/pixel checkouts)
endif

$(call inherit-product, vendor/pixel/clocks/products/clocks.mk)
$(call inherit-product, vendor/pixel/gms/products/gms.mk)
$(call inherit-product, vendor/pixel/gsans/products/gsans.mk)
$(call inherit-product, vendor/pixel/launcher/products/launcher.mk)
$(call inherit-product, vendor/pixel/sounds/products/sounds.mk)
$(call inherit-product, device/lenovo/tb132fu/tb132fu-themepicker.mk)

# The Pixel GMS base is packaged in an EROFS APEX, but the accepted TB132FU
# 4.19 kernel intentionally has no EROFS filesystem. apexd therefore leaves the
# otherwise valid APEX inactive. Use its unchanged Google-signed base APK as a
# conventional privileged product app and omit only the unusable wrapper.
PRODUCT_PACKAGES += PrebuiltGmsCoreVicDirect

# The presigned Google printer recommendation app replaces the AOSP app
# without inheriting its revocable local network permission.
PRODUCT_COPY_FILES += \
    vendor/pixel/gms/common/tb132fu-compat/default-permissions-tb132fu-gms.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/default-permissions/default-permissions-tb132fu-gms.xml \
    device/lenovo/tb132fu/permissions/default-permissions-tb132fu-print.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/default-permissions/default-permissions-tb132fu-print.xml \
    device/lenovo/tb132fu/prebuilt/bootanimation.zip:$(TARGET_COPY_OUT_PRODUCT)/media/bootanimation.zip

# The generated Pixel prebuilts intentionally live under vendor/pixel while
# installing into framework-owned partitions. Exempt only this pinned path;
# owner and install-path enforcement remains active for every other vendor
# module in the native product.
VENDOR_EXCEPTION_PATHS += pixel

PRODUCT_PRODUCT_PROPERTIES += \
    ro.tb132fu.build.gapps=true \
    ro.tb132fu.build.variant=purepixel
else ifeq ($(WITH_GAPPS),false)
WITH_GMS := false

PRODUCT_PRODUCT_PROPERTIES += \
    ro.tb132fu.build.gapps=false \
    ro.tb132fu.build.variant=aosp
else
$(error WITH_GAPPS must be exactly true or false, got '$(WITH_GAPPS)')
endif
