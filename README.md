# Pure Pixel 17.2 R13 Android device tree

Android 17.2 device configuration for the Lenovo Tab P11 Pro Gen 2 (TB132FU).
It contains the device makefiles, resource overlays, SELinux policy, recovery
integration, and Android-side Boot Arch app and service.
R13 pairs the Android 17.2 QPR2 platform with Linux 6.12.119 K7 and the
December 1, 2026 platform security level.

R13 updates USB-C display audio routing, local printer discovery permissions
and SDR color configuration. Its Boot Arch catalog and support packages
select the same K7 kernel as Android. The original Lenovo vendor image
retains its December 5, 2024 security patch level.

## Build inputs

Start with the [pinned Android 17.2 platform integration](https://github.com/error311/purepixel17-tb132fu-platform/tree/purepixel17-r13-k7).
Place this tree in `device/lenovo/tb132fu` and build the matching
[Linux 6.12.119 K7 source](https://github.com/error311/tb132fu-kernel/tree/purepixel17-r13-k7) with the matching radio modules.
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

## Boot Arch

R13 supports preserving updates for existing managed Arch installations.
Use **Update Arch support** in Boot Arch. After the maintenance restart,
reopen Boot Arch in Android and choose **Continue support update**.
The app verifies the clone through the native maintenance path before applying packages.

[Matching Arch integration source](https://github.com/error311/tb132fu-arch/tree/purepixel17-r13-k7)

[Pure Pixel 17 R7 source branch](https://github.com/error311/android_device_lenovo_tb132fu/tree/purepixel17-tb132fu-r7)

[Pure Pixel 17 R6 source branch](https://github.com/error311/android_device_lenovo_tb132fu/tree/purepixel17-tb132fu-r6)
