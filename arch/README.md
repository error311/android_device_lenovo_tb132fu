# Boot Arch Android integration

This directory contains the Boot Arch app, Binder interface, and the native
service built into Pure Pixel. It shares the kernel and installation contracts
with the native Arch sources. The public verification key is used to verify
catalog and support manifests.

The Android app manages the optional Arch installation on a portable microSD
card and checks that its kernel support matches the Android kernel. The Arch
image and matching support packages are supplied separately.

## Boot Arch 1.0

The app adjusts its layout to the current window bounds and the active
theme. Installation details show the original base image separately
from the installed support version. A managed installation can keep its
preview base label after a successful support upgrade.

The signed support manifest identifies eligible installations. The service
compares the installed profile and running kernel, then offers the supported
update paths. A signed support ZIP can also supply the packages offline.
On eligible cards, maintenance prepares changed blocks from a read-only
source. After Android returns, the app saves recovery data and verifies
the update before enabling native boot. Continue from the app or its
notification. Keep the card inserted until the operation completes.

See [Arch Linux ARM for TB132FU](https://github.com/error311/tb132fu-arch/tree/purepixel17-r14-k8)
for the native system and package sources.
