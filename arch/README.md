# Boot Arch Android integration

This directory contains the Boot Arch app, Binder interface, and the native
service built into Pure Pixel. It shares the kernel and installation contracts
with the native Arch sources. The public verification key is used to verify
catalog and support manifests.

The Android app manages the optional Arch installation on a portable microSD
card and checks that its kernel support matches the Android kernel. The Arch
preview image and matching support packages are supplied separately.
