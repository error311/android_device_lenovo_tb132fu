LOCAL_PATH := $(call my-dir)

# The private 6.12 radio trial selects these modules through device.mk.
# Keep their ELF bytes intact and under a versioned system_ext path.
include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_conninfra
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := conninfra.ko
LOCAL_SRC_FILES := conninfra.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_connfem
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := connfem.ko
LOCAL_SRC_FILES := connfem.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_bluetooth
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := bluetooth.ko
LOCAL_SRC_FILES := bluetooth.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_btif_drv
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := btif_drv.ko
LOCAL_SRC_FILES := btif_drv.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_bt_drv_6893
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := bt_drv_6893.ko
LOCAL_SRC_FILES := bt_drv_6893.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_wmt_chrdev_wifi
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := wmt_chrdev_wifi.ko
LOCAL_SRC_FILES := wmt_chrdev_wifi.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)

include $(CLEAR_VARS)
LOCAL_MODULE := tb132fu_612_wlan_drv_gen4m
LOCAL_MODULE_CLASS := ETC
LOCAL_MODULE_STEM := wlan_drv_gen4m.ko
LOCAL_SRC_FILES := wlan_drv_gen4m.ko
LOCAL_MODULE_PATH := $(TARGET_OUT_SYSTEM_EXT)/lib/modules/tb132fu-612-v177
include $(BUILD_PREBUILT)
