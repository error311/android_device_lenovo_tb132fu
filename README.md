# Pure Pixel 17 R7 Android device tree

Android 17 device configuration for the Lenovo Tab P11 Pro Gen 2 (TB132FU).
It contains the device makefiles, resource overlays, SELinux policy, recovery
integration, and Android-side Boot Arch app and service.

## Build inputs

Start with the [pinned Android 17 platform integration](https://github.com/error311/purepixel17-tb132fu-platform).
Place this tree in `device/lenovo/tb132fu` and build the matching
[6.12 kernel and radio modules](https://github.com/error311/tb132fu-kernel).
The Android source tree expects the matching module files under
`prebuilt-kernel-6.12-v177/`. The loader also depends on the corresponding
Lenovo firmware and calibration on the tablet.

Provide the required Google, Lenovo and generated build inputs locally.
These include the extracted Lenovo PenService APK, pen audio assets, and
generated boot animation archives. See [GAPPS.md](GAPPS.md) for the Android
product dependency scope and the product makefiles for the expected paths.

Use the supplied build wrapper with the intended build variant and its
matching source and output directories. Preserve the original licenses of
upstream code and assets.

[Pure Pixel 17 R6 source branch](https://github.com/error311/android_device_lenovo_tb132fu/tree/purepixel17-tb132fu-r6)
