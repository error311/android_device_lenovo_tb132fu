#!/system/bin/sh
[ "$(id -Z)" = u:r:tb132fu_bootstrap:s0 ] || exit 90
# One boot-time start; no restart, reset, admission override or ongoing actor.
set -f
umask 077
GUARD=/proc/tb132fu_camera_native_guard
WAKELOCK=/sys/power/wake_lock
WAKEUNLOCK=/sys/power/wake_unlock
KMSG=/dev/kmsg
LOCK=tb132fu-camera-startup-$$
held=0
state=unobserved
first=
# shellcheck disable=SC2329 # Called by the EXIT trap's finish function.
release() {
    if [ "$held" = 1 ]; then
        if printf '%s\n' "$LOCK" > "$WAKEUNLOCK"; then held=0; return 0; fi
        note "wake_release_failed; native timed backing retained"
        return 1
    fi
    return 0
}
# shellcheck disable=SC2329 # Installed as the EXIT trap below.
finish() { r=$?; trap - EXIT; release || { [ "$r" != 0 ] || r=97; }; exit "$r"; }
trap finish EXIT
trap 'exit 125' HUP INT TERM
note() { printf 'TB132FU_CAMERA_STARTUP %s\n' "$*" > "$KMSG" 2>/dev/null || :; }
fail() { note "failure=$1 first=$first last=$state"; exit "$2"; }
[ "$(getprop ro.boot.tb132fu_r)" = v514 ] || fail wrong_image 90
[ "$(getprop sys.boot_completed)" = 1 ] || fail boot_incomplete 91
[ "$(getprop init.svc.camerahalserver)" = stopped ] || fail service_not_stopped 92
# Six fresh samples use the kernel admission boundary. Capture startup now
# settles its kernel-owned CPU limits before the hardware grant; no extra45C gate.
# The native active cutoff remains independent.
# Kernel parses this literal as u64 nanoseconds; no shell 64-bit arithmetic.
# Automatically expires after 90s even if this process is killed.
printf '%s 90000000000\n' "$LOCK" > "$WAKELOCK" || fail wake_hold 93
held=1
good=0
i=0
while [ "$i" -lt 300 ]; do
    state=$(cat "$GUARD" 2>/dev/null) || state=read_failed
    [ -n "$first" ] || first=$state
    if printf '%s\n' "$state" | grep -Eq '^enabled=1 phase=1 ready=1 error=0 owner=0 generation=0 deadline_ns=0 cpu_ns=[0-9]+ thermal_ns=[0-9]+ max_mC=-?[0-9]+ snapshot_ret=0$'; then
        temp=${state##* max_mC=}
        temp=${temp%% *}
        good=$((good + 1))
        if [ "$good" -lt 6 ]; then i=$((i + 1)); sleep 0.2; continue; fi
        note "admitted=$state first=$first"
        # Successful exec preserves this tracked service PID. Exit zero from
        # the fixed offer operation transfers the still-active timed hold to
        # PID1; signal/nonzero/expired results cannot start the camera later.
        # shellcheck disable=SC2093 # Deliberately replace the tracked service PID.
        exec tb132fu-startup --camera-offer
        fail handoff_exec 98
    fi
    good=0
    i=$((i + 1))
    sleep 0.2
done
fail admission_timeout 96

