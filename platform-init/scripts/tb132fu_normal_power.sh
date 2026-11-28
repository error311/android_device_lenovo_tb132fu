#!/system/bin/sh
[ "$(id -Z)" = u:r:tb132fu_bootstrap:s0 ] || exit 90
set -eu
field() { printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }
phase=identity
finish() { r=$?; trap - EXIT; if [ "$r" != 0 ]; then setprop sys.tb132fu.normal_power_status "failed_$phase" || :; printf 'TB132FU_NORMAL_POWER failed=%s rc=%s\n' "$phase" "$r" > /dev/kmsg || :; fi; exit "$r"; }
trap finish EXIT
[ "$(getprop ro.boot.tb132fu_r)" = v514 ]
[ "$(getprop sys.boot_completed)" = 1 ]
[ "$(getprop init.svc.camerahalserver)" = running ]
P=/sys/module/cpuidle_psci/parameters
M=/sys/devices/platform/10012000.dvfsrc
I=/sys/module/mediatek_drm_v1/parameters/fitted_command_idle
phase=MM
printf '0\n' > "$I"
printf '1\n' > "$M/mm_max_step"
printf 'on\n' > "$M/power/control"
[ "$(cat "$M/mm_max_step")" = 1 ]
[ "$(cat "$M/power/control")" = on ]
phase=MDP
D=/sys/module/mtk_iommu/parameters/fitted_mdp_power_idle
printf '1\n' > "$D"
[ "$(cat "$D")" = 1 ]
phase=MM
printf 'auto\n' > "$M/power/control"
[ "$(cat "$M/power/control")" = auto ]
phase=display
# A dark/DOZE or second display legitimately defers arming. The kernel keeps
# requested policy pending and rechecks it on a real frame; never fake idle.
printf '1\n' > "$I" || :
s=$(cat "$I")
[ "$(field "$s" requested)" = 1 ]
[ "$(field "$s" ready)" = 1 ]
[ "$(field "$s" error)" = 0 ]
[ "$(field "$s" inverse_error)" = 0 ]
[ "$(field "$s" failed_packet)" = 0 ]
phase=CPU
s=$(cat "$P/fitted_cpu_idle_background")
[ "$(field "$s" error)" = 0 ]
# This is a single fresh boot request, not an idempotent AUTO setter.
printf 'mcusys:auto\n' > "$P/fitted_cpu_idle_background"
s=$(cat "$P/fitted_cpu_idle_background")
# maximum is the currently admitted epoch, and may temporarily be zero.
# A successful explicit mcusys request plus the persistent policy is admission.
[ "$(field "$s" enabled)" = 1 ]
[ "$(field "$s" policy_deadline_ns)" = 18446744073709551615 ]
[ "$(field "$s" error)" = 0 ]
phase=UFS
H=/sys/bus/platform/devices/11270000.ufshci
U=/sys/module/ufs_mediatek/parameters
[ -d "$H" ]
[ -e "$U/fitted_runtime_link_idle" ]
[ -e "$U/fitted_runtime_host_idle" ]
host=$(readlink -f "$H")
wlun=
lus=
ordinary=0
for d in /sys/bus/scsi/devices/*; do
 case "${d##*/}" in *[!0-9:]*|'') continue ;; esac
 real=$(readlink -f "$d")
 case "$real" in
  "$host"/*)
   case "${d##*/}" in
    *:49488) [ -z "$wlun" ]; wlun=$d ;;
    *) lus="$lus $d"; ordinary=$((ordinary + 1)) ;;
   esac
   ;;
 esac
done
[ -n "$wlun" ]
[ "$ordinary" = 5 ]
# Native parent/child RPM owns entry and the checked inverse. Retain fixedVCC,
# ACTIVEdevice/H8 level1 and the qualified IRQ/DMA/clock failure quarantine.
printf 'Y\n' > "$U/fitted_runtime_link_idle"
printf 'Y\n' > "$U/fitted_runtime_host_idle"
for d in $lus; do
 printf '15\n' > "$d/power/autosuspend_delay_ms"
 printf 'auto\n' > "$d/power/control"
 [ "$(cat "$d/power/autosuspend_delay_ms")" = 15 ]
 [ "$(cat "$d/power/control")" = auto ]
done
printf 'auto\n' > "$wlun/power/control"
printf 'auto\n' > "$H/power/control"
[ "$(cat "$U/fitted_runtime_link_idle")" = Y ]
[ "$(cat "$U/fitted_runtime_host_idle")" = Y ]
[ "$(cat "$wlun/power/control")" = auto ]
[ "$(cat "$H/power/control")" = auto ]
setprop sys.tb132fu.normal_power_status ready
setprop sys.tb132fu.normal_power_ready 1
printf 'TB132FU_NORMAL_POWER ready MM=auto max_step=1 display=requested CPU=mcusys:auto UFS=runtime:auto\n' > /dev/kmsg || :

