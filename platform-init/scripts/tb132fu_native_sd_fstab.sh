#!/system/bin/sh
# Read-only preflight. Its tracked successful reap authorizes PID1's fixed
# checked bind transaction before this early-fs exec_start can be retired.
set -f
[ "$(id -Z)" = u:r:tb132fu_bootstrap:s0 ] || exit 90
[ "$(getprop ro.boot.tb132fu_r)" = v514 ] || exit 90
source=/system_ext/etc/tb132fu-startup/fstab.mt8797
target=/vendor/etc/fstab.mt8797
old=9b841e46e3424b46d19126b3f31a269075f5f6a6fb8489b7cd025cb2aeeee0c8
new=8d145adeb87b823d261449921a7114f8017c0a23416d7f65cf5dbd8081df8194
actual=$(sha256sum "$source") || exit 93
[ "${actual%% *}" = "$new" ] || exit 94
actual=$(sha256sum "$target") || exit 91
actual=${actual%% *}
[ "$actual" = "$old" ] || [ "$actual" = "$new" ] || exit 92
exit 0
