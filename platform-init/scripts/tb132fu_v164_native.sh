#!/system/bin/sh
# Keep the existing fixed clear/query transactions, without a /data/local test
# directory, per-device executable or general-purpose Binder command interface.
[ "$(id -Z)" = u:r:tb132fu_bootstrap:s0 ] || exit 90
i=0
first=
while [ "$i" -lt 40 ]; do
    clear=$(timeout -s KILL 1 /system/bin/service call SurfaceFlinger 1008 i32 0 2>&1)
    [ -n "$first" ] || first=$clear
    mode=$(timeout -s KILL 1 /system/bin/service call SurfaceFlinger 1010 2>&1)
    if printf '%s\n' "$mode" | grep -Eq '0x00000010: *00000000'; then
        setprop sys.tb132fu.composition_status ready || :
        log -p i -t TB132FU-Startup 'native composition verified' || :
        exit 0
    fi
    i=$((i + 1))
    sleep 0.1
done
setprop sys.tb132fu.composition_status failed || :
log -p e -t TB132FU-Startup "native composition failed first=$first last=$mode" || :
exit 94
