#!/system/bin/sh
[ "$(id -Z)" = u:r:tb132fu_bootstrap:s0 ] || exit 90
set -eu
[ "$(getprop ro.boot.tb132fu_r)" = v514 ]
[ "$(getprop sys.tb132fu.normal_power_ready)" = 1 ]
P=/sys/module/cpuidle_psci/parameters
field() { printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }
s=$(cat "$P/fitted_system_s2idle_policy")
[ "$(field "$s" error)" = 0 ]
if [ "$(field "$s" enabled)" != 1 ]; then printf 'auto\n' > "$P/fitted_system_s2idle_policy"; fi
s=$(cat "$P/fitted_system_s2idle_policy")
[ "$(field "$s" enabled)" = 1 ]
[ "$(field "$s" error)" = 0 ]
setprop sys.tb132fu.normal_sleep_status ready
printf 'TB132FU_NORMAL_SLEEP qualified AUTO enabled\n' > /dev/kmsg || :

