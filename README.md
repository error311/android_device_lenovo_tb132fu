# Pure Pixel 17.2 R14 Android device tree

Android 17.2 device configuration for the Lenovo Tab P11 Pro Gen 2 (TB132FU).
It contains the device makefiles, resource overlays, SELinux policy, recovery
integration, and Android-side Boot Arch app and service.
R14 pairs the Android 17.2 QPR2 platform with Linux 6.12.119 K8 and the
December 1, 2026 platform security level.

R14 reduces background Bluetooth LE scanning, updates the Boot Arch interface
and adds faster preserving updates for eligible Arch installations. Android
and Arch share the K8 kernel. The original Lenovo vendor image retains its
December 5, 2024 security patch level.

The revision 4 sources pair the December 19 kernel with
release-20261220.1 and support-20261220.1. Use the matching
platform patches for SurfaceFlinger and System updates.

## Build inputs

Start with the [pinned Android 17.2 platform integration](https://github.com/error311/purepixel17-tb132fu-platform/tree/purepixel17-r14-k8-rev4).
Place this tree in `device/lenovo/tb132fu` and build the matching
[Linux 6.12.119 K8 source](https://github.com/error311/tb132fu-kernel/tree/purepixel17-r14-k8-rev4) with the matching radio modules.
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

After upgrading Android, open Boot Arch and choose **Update Arch support**
on a compatible managed installation. Keep the card in place. When Android
returns, tap **Finish update** or **Finish verification** in Boot Arch or its
notification. See [the Boot Arch notes](arch/README.md) for details.

[Matching Arch integration source](https://github.com/error311/tb132fu-arch/tree/purepixel17-r14-k8-rev4)

[Pure Pixel 17 R7 source branch](https://github.com/error311/android_device_lenovo_tb132fu/tree/purepixel17-tb132fu-r7)

[Pure Pixel 17 R6 source branch](https://github.com/error311/android_device_lenovo_tb132fu/tree/purepixel17-tb132fu-r6)
