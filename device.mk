# Copyright (C) 2026
# SPDX-License-Identifier: Apache-2.0

LOCAL_PATH := device/lenovo/tb132fu

# Compose a normal multi-partition AOSP tablet product. This deliberately does
# not inherit gsi_release.mk, PHH/TrebleDroid, a universal overlay catalog, or a
# foreign-device product. Architecture definitions from core_64_bit are shared
# platform build rules, not GSI device behavior.
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/handheld_system.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/handheld_system_ext.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/handheld_product.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/languages_full.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/updatable_apex.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/large_screen_common.mk)
$(call inherit-product-if-exists, frameworks/base/data/sounds/AllAudio.mk)

PRODUCT_USE_DYNAMIC_PARTITIONS := true
PRODUCT_USE_DYNAMIC_PARTITION_SIZE := true
PRODUCT_SOONG_NAMESPACES += bootable/deprecated-ota
PRODUCT_PACKAGES += tb132fu-crash-archive

# Lenovo's public firmware packages populate only slot A. A controlled R2
# experiment proved that synthesizing and booting a complete B-side chain can
# make the proprietary boot firmware restore the global locked state. Pure
# Pixel therefore deliberately does not advertise or build an A/B OTA path.

# Keep the stock device's 4 KiB ABI. The frozen vendor/ODM stack is not 16 KiB
# compatible.
PRODUCT_MAX_PAGE_SIZE_SUPPORTED := 4096
PRODUCT_NO_BIONIC_PAGE_SIZE_MACRO := true

# The accepted v85/v86 4.19 configs have CONFIG_USERFAULTFD disabled and do
# not provide the MREMAP_DONTUNMAP contract required by ART's UFFD collector.
# Keep the normal concurrent-moving collector instead of relying on the build
# system's unknown-kernel default.
PRODUCT_ENABLE_UFFD_GC := false

# The tablet launched with product API 31 on a board-first API 30 vendor. Keep
# the framework compatibility payloads for that frozen vendor ABI.
PRODUCT_SHIPPING_API_LEVEL := 31
PRODUCT_EXTRA_VNDK_VERSIONS := 31

# Emit only framework-owned logical partitions during bring-up. Boot is built
# by the kernel pipeline; vendor/ODM and all firmware remain byte-preserved.
PRODUCT_BUILD_BOOT_IMAGE := false
PRODUCT_BUILD_CACHE_IMAGE := false
PRODUCT_BUILD_DEBUG_BOOT_IMAGE := false
PRODUCT_BUILD_DEBUG_VENDOR_BOOT_IMAGE := false
PRODUCT_BUILD_ODM_IMAGE := false
PRODUCT_BUILD_ODM_DLKM_IMAGE := false
PRODUCT_BUILD_PRODUCT_IMAGE := true
PRODUCT_BUILD_RAMDISK_IMAGE := false
PRODUCT_BUILD_SUPER_EMPTY_IMAGE := false
PRODUCT_BUILD_SUPER_PARTITION := false
PRODUCT_BUILD_SYSTEM_DLKM_IMAGE := false
PRODUCT_BUILD_SYSTEM_EXT_IMAGE := true
PRODUCT_BUILD_SYSTEM_IMAGE := true
PRODUCT_BUILD_USERDATA_IMAGE := false
PRODUCT_BUILD_VENDOR_BOOT_IMAGE := false
PRODUCT_BUILD_VENDOR_DLKM_IMAGE := false
PRODUCT_BUILD_VENDOR_IMAGE := false

PRODUCT_ENFORCE_ARTIFACT_PATH_REQUIREMENTS := relaxed
# Retain full owner/path enforcement for vendor-tree modules while allowing an
# optional product layer to name a narrowly scoped exception path. Using the
# vendor-product form is otherwise equivalent to PRODUCT_RESTRICT_VENDOR_FILES.
VENDOR_PRODUCT_RESTRICT_VENDOR_FILES := all

# Preserve CPU time-in-state accounting on the pre-BTF 4.19 kernel. The
# loader selects this object only on kernels older than 5.10.
PRODUCT_PACKAGES += \
    Aperture \
    audio.bluetooth.purepixel \
    charger_res_images \
    FaceUnlock \
    LenovoPenService \
    PurePixelWallpaper \
    tb132fu_audio_hal_pcm16 \
    tb132fu_audio_primary_framefix \
    tb132fu_audio_primary_pcm16 \
    tb132fu_thermal_native_cooling \
    libtb132fu_hevc_sei_compat \
    tb132fu_vcodec_sei_delegate \
    tb132fu-vcodec-prepare \
    Updater \
    timeInStateLegacy.bpf \
    TB132FUFrameworkDisplayPowerOverlay \
    TB132FULenovoPenImeDefaultsOverlay \
    TB132FUSettingsOverlay \
    TB132FUSettingsProviderDefaultsOverlay \
    TB132FUSystemUIAodOverlay

PRODUCT_SYSTEM_PROPERTIES += \
    ro.audio.monitorRotation=true \
    ro.purepixel.audio.mtk_channel_rotation=true \
    ro.purepixel.audio_policy.product_override=true \
    persist.adb.watchdog=0 \
    persist.sys.tb132fu.dt2w=1 \
    persist.sys.tb132fu.charge_limit=0 \
    ro.purepixel.harden.aee=1 \
    ro.purepixel.harden.factory=1 \
    ro.purepixel.harden.getgameserver=1 \
    ro.purepixel.harden.performance=1 \
    ro.purepixel.harden.vndservicemanager=0 \
    ro.bootanim.set_orientation_logical_0=ORIENTATION_90 \
    ro.updater.install_enabled=true \
    ro.face.sense_service=true \
    ro.bpf.platform_kver_override=5.10.0 \
    ro.charger_mode_autoboot=false \
    ro.custom.security_patch=$(PLATFORM_SECURITY_PATCH) \
    ro.enable_boot_charger_mode=false \
    ro.minui.pixel_format=BGRA_8888 \
    ro.product.charger.boot_min_cap=3 \
    ro.surface_flinger.set_touch_timer_ms=1000 \
    ro.surface_flinger.tb132fu_legacy_backlight_nits=true \
    ro.vendor.mtk_aod_support=1

# AOSP Test Harness Mode makes adbd arm a ten-minute no-client watchdog whose
# expiry directly reboots to the bootloader. Full recovery OTAs correctly
# preserve userdata, including a stale persist.sys.test_harness value left by
# development Setup Wizard qualification. Keep the consumer tablet fail-safe:
# this explicit property overrides that fallback without weakening ADB
# authentication or making either persistent property writable by shell.

# Pure Pixel's default is a static, event-driven wallpaper service that follows
# light/dark mode. Existing users retain their selected wallpaper; this default
# is applied only when Android initializes wallpaper state for a new user.

# Keep powered-off charging in the AOSP charger UI instead of automatically
# starting Android at three percent. A held Power button still requests a full
# reboot, subject to the independent three-percent minimum above. Keep the
# in-place boot-from-charger transition disabled: its inherited MTK display
# state has not been qualified. Charging itself remains owned by the kernel.

# Use the existing AOSP charger renderer/artwork and its percentage text field.
# The upstream recovery font contains the normal/bold 18x32 ASCII glyphs.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/charger/animation.txt:$(TARGET_COPY_OUT_PRODUCT)/etc/res/values/charger/animation.txt \
    bootable/recovery/tests/testdata/font.png:$(TARGET_COPY_OUT_PRODUCT)/etc/res/images/charger/tb132fu_percent_font.png \
    system/core/healthd/images/battery_scale.png:$(TARGET_COPY_OUT_PRODUCT)/etc/res/images/charger/battery_scale.png \
    system/core/healthd/images/battery_fail.png:$(TARGET_COPY_OUT_PRODUCT)/etc/res/images/charger/battery_fail.png \
    system/core/healthd/images/battery_overheat.png:$(TARGET_COPY_OUT_PRODUCT)/etc/res/images/charger/battery_overheat.png

# Lenovo's frozen vendor image selects the obsolete non-threaded SkiaGL
# backend. Android 17 always wraps RenderEngine in a worker thread, but passing
# Threaded::No to the inner Skia engine disables its external-buffer texture
# cache and forces SurfaceFlinger to re-import every client layer every frame.
# Product properties load after vendor properties, so override stale Lenovo
# values without modifying the preserved vendor partition. Lenovo advertises
# Virtual A/B even though its public firmware populates only slot A. R2 forces
# the classic recovery updater and never generates or activates a B-side
# payload.
PRODUCT_PRODUCT_PROPERTIES += \
    debug.renderengine.backend=skiaglthreaded \
    ro.surface_flinger.supports_background_blur=1 \
    ro.surface_flinger.has_HDR_display=true \
    ro.build.ab_update=false \
    ro.virtual_ab.compression.enabled=false \
    ro.virtual_ab.enabled=false \
    ro.virtual_ab.userspace.snapshots.enabled=false

# The unlocked boot state otherwise makes adbd treat an absent property as
# authentication disabled. Keep userdebug convenient for controlled bring-up,
# but require host-key authentication whenever a hardened user build enables
# USB debugging explicitly.
ifeq ($(TARGET_BUILD_VARIANT),user)
# AOSP already emits this mandatory property for user builds.
ifneq ($(TARGET_BUILD_VARIANT),user)
PRODUCT_SYSTEM_PROPERTIES += ro.adb.secure=1
endif
endif

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/audio/audio_policy_configuration_a2dp_offload_disabled.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/audio_policy_configuration_a2dp_offload_disabled.xml \
    $(LOCAL_PATH)/prebuilt-local/audio-speaker-profile/audio_effects.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/overlay/tb132fu-audio/audio_effects.xml \
    $(LOCAL_PATH)/prebuilt-local/audio-speaker-profile/dax-default.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/overlay/tb132fu-audio/dax-default.xml \
    $(LOCAL_PATH)/prebuilt-local/audio-speaker-profile/audio_device.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/overlay/tb132fu-audio/audio_device.xml \
    $(LOCAL_PATH)/prebuilt-local/audio-speaker-profile/default_volume_tables.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/overlay/tb132fu-audio/default_volume_tables.xml \
    $(LOCAL_PATH)/media-codecs/media_codecs_c2.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/overlay/tb132fu-media/media_codecs_c2.xml \
    $(LOCAL_PATH)/displayconfig/default.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/displayconfig/default.xml \
    $(LOCAL_PATH)/displayconfig/display_id_0.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/displayconfig/display_id_0.xml \
    $(LOCAL_PATH)/init.tb132fu.rc:$(TARGET_COPY_OUT_SYSTEM)/etc/init/init.tb132fu.rc \
    $(LOCAL_PATH)/permissions/privapp-permissions-lenovo-penservice.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/privapp-permissions-lenovo-penservice.xml \
    $(LOCAL_PATH)/sysconfig/tb132fu-aperture-app-lock-exempt.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/tb132fu-aperture-app-lock-exempt.xml \
    $(LOCAL_PATH)/sysconfig/tb132fu-pixel-ai-associations.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/tb132fu-pixel-ai-associations.xml \
    $(LOCAL_PATH)/etc/appcompat/compat_framework_overrides.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/appcompat/compat_framework_overrides.xml \
    $(LOCAL_PATH)/etc/pen/pen_config.xml:$(TARGET_COPY_OUT_SYSTEM)/etc/pen/pen_config.xml \
    $(LOCAL_PATH)/media/audio/ui/pen_mono.wav:$(TARGET_COPY_OUT_PRODUCT)/media/audio/ui/pen_mono.wav \
    $(LOCAL_PATH)/media/audio/ui/pen_sound.ogg:$(TARGET_COPY_OUT_PRODUCT)/media/audio/ui/pen_sound.ogg \
    $(LOCAL_PATH)/tb132fu-no-telephony.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/tb132fu-no-telephony.xml \
    frameworks/native/data/etc/android.hardware.biometrics.face.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/android.hardware.biometrics.face.xml \
    packages/wallpapers/LivePicker/android.software.live_wallpaper.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/android.software.live_wallpaper.xml \
    frameworks/native/data/etc/android.software.freeform_window_management.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/android.software.freeform_window_management.xml

# Private 6.12 radio cohort. Keep ordinary K52 product builds unchanged;
# the init action also requires a matching boot_a ABI marker before loading.
ifeq ($(TB132FU_612_RADIO_TRIAL),true)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/init.tb132fu-612-radio.rc:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/init/init.tb132fu-612-radio.rc
PRODUCT_PACKAGES += \
    tb132fu_612_conninfra \
    tb132fu_612_connfem \
    tb132fu_612_bluetooth \
    tb132fu_612_btif_drv \
    tb132fu_612_bt_drv_6893 \
    tb132fu_612_wmt_chrdev_wifi \
    tb132fu_612_wlan_drv_gen4m \
    tb132fu-radio-init \
    tb132fu-startup

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/platform-init/scripts/tb132fu_camera_startup.sh:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/tb132fu-startup/tb132fu_camera_startup.sh \
    $(LOCAL_PATH)/platform-init/scripts/tb132fu_native_sd_fstab.sh:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/tb132fu-startup/tb132fu_native_sd_fstab.sh \
    $(LOCAL_PATH)/platform-init/scripts/tb132fu_normal_power.sh:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/tb132fu-startup/tb132fu_normal_power.sh \
    $(LOCAL_PATH)/platform-init/scripts/tb132fu_normal_sleep.sh:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/tb132fu-startup/tb132fu_normal_sleep.sh \
    $(LOCAL_PATH)/platform-init/scripts/tb132fu_v164_native.sh:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/tb132fu-startup/tb132fu_v164_native.sh \
    $(LOCAL_PATH)/platform-init/fstab.mt8797:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/tb132fu-startup/fstab.mt8797
endif

# Optional integrated Google-services package layer. Clean AOSP remains the
# default; use WITH_GAPPS=true for an explicitly identified private build.
# Pixel presentation is intentionally a separate later layer.
$(call inherit-product, $(LOCAL_PATH)/gapps.mk)

TARGET_SYSTEM_PROP := $(LOCAL_PATH)/system.prop

# A17 loads this native CPU override after Lenovo vendor task profiles.
# Keep supported CPU routes/attributes; all limits and cpusets stay native.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/task_profiles_native612.json:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/task_profiles.json

# Qualified shared-kernel Arch boot frontend; no boot/partition writer.
ifeq ($(TB132FU_612_RADIO_TRIAL),true)
PRODUCT_PACKAGES += PurePixelArch
endif
