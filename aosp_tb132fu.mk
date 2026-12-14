# Copyright (C) 2026
# SPDX-License-Identifier: Apache-2.0

$(call inherit-product, device/lenovo/tb132fu/device.mk)

PRODUCT_NAME := aosp_tb132fu
PRODUCT_DEVICE := tb132fu
PRODUCT_BRAND := Lenovo
# Match Lenovo system, vendor and ODM naming on the fitted TB132FU.
PRODUCT_MODEL := TB132FU
PRODUCT_MANUFACTURER := LENOVO

PRODUCT_SYSTEM_BRAND := Lenovo
PRODUCT_SYSTEM_DEVICE := tb132fu
PRODUCT_SYSTEM_MODEL := TB132FU
PRODUCT_SYSTEM_MANUFACTURER := LENOVO

PRODUCT_CHARACTERISTICS := tablet
