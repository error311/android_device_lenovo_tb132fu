#!/usr/bin/env bash

set -euo pipefail

usage() {
    cat <<'EOF'
Usage: device/lenovo/tb132fu/build-tb132fu-a17.sh {aosp|gapps} [target ...]

Builds the Android 17 TB132FU product with bounded host memory use.
The default targets are systemimage, systemextimage, productimage, and
check-vintf-all.

This wrapper is mandatory. The TB132FU product fails closed when a build mode
is not explicitly selected, preventing raw `m` commands from silently changing
an existing output tree between AOSP and GApps compositions.

Optional environment overrides:
  TB132FU_BUILD_JOBS       Ninja parallelism (default: 4)
  TB132FU_GOMEMLIMIT       Go/Soong memory limit (default: 40GiB)
  TB132FU_BUILD_VARIANT    Android variant: userdebug or user (default: userdebug)
  TB132FU_BUILD_NUMBER     Stable single-word incremental identifier; required
                           for user builds (example: PurePixel17.TB132FU.R1)
  TB132FU_PREFLIGHT_ONLY   Validate inputs/resources and stop before Soong
  TB132FU_USER_BUILD_APPROVED
                           Must be true before a non-preflight user build
  TB132FU_INSTALLCLEAN_APPROVED
                           Exact output name (out or out-userdebug) required
                           before this wrapper may run installclean
  TB132FU_MIN_FREE_GIB     User-build filesystem floor (default: 45)
  TB132FU_MIN_SWAP_GIB     User-build active-swap floor (default: 32)
EOF
}

if [[ $# -lt 1 ]]; then
    usage >&2
    exit 2
fi

mode=$1
shift

case "$mode" in
    aosp)
        gapps=false
        composition=aosp-r19-v1
        ;;
    gapps)
        gapps=true
        composition=purepixel-cp4a-261205-r8-v1-no-living-universe
        ;;
    *)
        usage >&2
        exit 2
        ;;
esac

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source_root=$(cd -- "$script_dir/../../.." && pwd)
project_root=$(cd -- "$source_root/../.." && pwd)
source_relative=${source_root#"$project_root"/}
local_tools=$(cd -- "$source_root/../native-tb132fu/tools" && pwd)
source_lock=${TB132FU_SOURCE_LOCK:-$project_root/config/tb132fu-source-lock.tsv}
[[ -s "$source_lock" ]] || {
    echo "Missing TB132FU source lock: $source_lock" >&2
    exit 1
}

declare -A locked_git_paths=()
declare -A locked_git_revisions=()
declare -A locked_file_paths=()
declare -A locked_file_hashes=()
accepted_kernel_number=52
# R7-dev02 proved that even a recovery-only ramdisk change no longer matches the
# boot hash descriptor trusted by an installed locked/GREEN R6 root. Ordinary
# R7 framework builds therefore remain pinned to the exact qualified R6/K52
# boot body; recovery or kernel work requires a separate matching-vbmeta trial.
accepted_kernel_artifact="kernel-${accepted_kernel_number}-r6-qualified-boot"
kernel_boot_path=
expected_boot_sha256=
locked_radio_trial=
native_kernel_boot_path=
native_kernel_boot_sha256=
native_kernel_input=false

while IFS=$'\t' read -r kind name path expected extra; do
    [[ -z "$kind" || "$kind" == \#* ]] && continue
    [[ -n "$name" && -n "$path" && -n "$expected" && -z "${extra:-}" ]] || {
        echo "Malformed TB132FU source-lock row: $kind $name" >&2
        exit 1
    }
    case "$kind" in
        git)
            [[ -z "${locked_git_paths[$name]:-}" ]] || {
                echo "Duplicate TB132FU source-lock git name: $name" >&2
                exit 1
            }
            locked_git_paths[$name]=$path
            locked_git_revisions[$name]=$expected
            ;;
        file)
            [[ -z "${locked_file_paths[$name]:-}" ]] || {
                echo "Duplicate TB132FU source-lock file name: $name" >&2
                exit 1
            }
            locked_file_paths[$name]=$path
            locked_file_hashes[$name]=$expected
            ;;
        artifact)
            if [[ "$name" == "$accepted_kernel_artifact" ]]; then
                kernel_boot_path=$path
                expected_boot_sha256=$expected
            fi
            if [[ "$name" == kernel-k1-boot ]]; then
                [[ -z "$native_kernel_boot_path" ]] || {
                    echo 'Duplicate shared kernel boot input.' >&2
                    exit 1
                }
                native_kernel_boot_path=$path
                native_kernel_boot_sha256=$expected
            fi
            ;;
        identity)
            if [[ "$name" == android-612-radio-trial ]]; then
                case "$expected" in
                    true|false) locked_radio_trial=$expected ;;
                    *) echo "Invalid 6.12 radio selection in source lock" >&2; exit 1 ;;
                esac
            fi
            ;;
        *)
            echo "Unknown TB132FU source-lock kind: $kind" >&2
            exit 1
            ;;
    esac
done <"$source_lock"

# Select the exact signed-off shared kernel input by digest.
# Keep the ordinary R6/K52 locked-root input and its exact hash unchanged.
if [[ -n "$native_kernel_boot_path" ]]; then
    [[ "$locked_radio_trial" == true && -n "${locked_file_paths[native-k1-source-checkpoint]:-}" ]] || {
        echo 'A native kernel requires the qualified radio profile and a pinned source checkpoint.' >&2
        exit 1
    }
    native_kernel_input=true
    # The K1 names in old locks are stable artifact IDs. They do not
    # describe uname. Use the selected kernel even on an Android-only update.
    accepted_kernel_number=native
    if [[ -n "${locked_file_paths[native-kernel-selection]:-}" ]]; then
        accepted_kernel_number=$(python3 -B - \
            "$project_root/${locked_file_paths[native-kernel-selection]}" \
            "${locked_file_hashes[native-kernel-selection]}" \
            "$project_root/${locked_file_paths[native-k1-source-checkpoint]}" \
            "${locked_file_hashes[native-k1-source-checkpoint]}" \
            "$native_kernel_boot_sha256" "$script_dir/arch/config/support-v1.json" <<'PY_KERNEL'
from pathlib import Path
import hashlib, json, re, sys


def locked(filename, expected):
    raw = Path(filename).read_bytes()
    if hashlib.sha256(raw).hexdigest() != expected:
        raise SystemExit("TB132FU native release receipt changed")
    return json.loads(raw)


plan = locked(sys.argv[1], sys.argv[2])
boot = locked(sys.argv[3], sys.argv[4])["kernel"]
target = json.loads(Path(sys.argv[6]).read_bytes())["target"]
number = plan["kernel_number"]
name = plan["kernel_release"]
if not (re.fullmatch(r"K[1-9][0-9]*", number)
        and name == plan["linux_version"] + "-tb132fu-" + number
        and boot["kernel_selection_sha256"] == sys.argv[2]
        and boot["kernel_number"] == number
        and boot["kernel_release"] == target["kernel_release"] == name
        and boot["build_date_utc"] == plan["build_date_utc"]
        and boot["Image_gz_sha256"] == target["kernel_image_sha256"]
        and boot["ELF_build_id"] == target["kernel_elf_build_id"]
        and boot["BTF_sha256"] == target["kernel_btf_sha256"]
        and boot["boot_sha256"] == sys.argv[5]):
    raise SystemExit("TB132FU kernel, boot and Arch release inputs disagree")
print("TB132FU native kernel", name, "built", plan["build_date_utc"], file=sys.stderr)
print(number)
PY_KERNEL
        ) || exit 1
    elif [[ -e "$script_dir/arch/config/support-v1.json" ]] &&
         ! python3 -B -c 'import json,sys; sys.exit(0 if json.load(open(sys.argv[1]))["schema_version"] in (1, 2) else 1)' \
              "$script_dir/arch/config/support-v1.json"; then
        echo 'Missing the kernel selection for this Boot Arch release.' >&2
        exit 1
    fi
    accepted_kernel_artifact=kernel-k1-boot
    kernel_boot_path=$native_kernel_boot_path
    expected_boot_sha256=$native_kernel_boot_sha256
fi

# Component and full-image builds use the radio profile selected by the lock.
if [[ -n "$locked_radio_trial" ]]; then
    if [[ -n "${TB132FU_612_RADIO_TRIAL+x}" && "${TB132FU_612_RADIO_TRIAL:-}" != "$locked_radio_trial" ]]; then
        echo 'TB132FU_612_RADIO_TRIAL conflicts with the selected source lock.' >&2
        exit 1
    fi
    export TB132FU_612_RADIO_TRIAL="$locked_radio_trial"
    printf 'TB132FU source-lock radio profile: %s\n' "$TB132FU_612_RADIO_TRIAL"
fi

if [[ "$native_kernel_input" == true ]]; then
    startup_cohort=${locked_file_paths[camera-installed-radio-cohort]:-}
    [[ -n "$startup_cohort" ]] || {
        echo 'Native kernel build requires the locked startup radio cohort.' >&2
        exit 1
    }
    python3 "$script_dir/tools/prepare-startup-cohort.py" \
        --cohort "$project_root/$startup_cohort" \
        --module-dir "$script_dir/prebuilt-kernel-6.12-v177" --alias v514
fi

[[ -n "$kernel_boot_path" && -n "$expected_boot_sha256" ]] || {
    echo "TB132FU source lock does not identify the accepted Kernel #${accepted_kernel_number} boot image as ${accepted_kernel_artifact}." >&2
    exit 1
}
prebuilt_boot_source=${TB132FU_PREBUILT_BOOT_IMAGE:-$project_root/$kernel_boot_path}
if [[ "$native_kernel_input" == true ]]; then
    # Stable staging filename required by existing BoardConfig and rollback tools.
    prebuilt_boot_staged=$script_dir/prebuilt-local/boot-k1.img
else
    prebuilt_boot_staged=$script_dir/prebuilt-local/boot-k${accepted_kernel_number}.img
fi
jobs=${TB132FU_BUILD_JOBS:-4}
go_limit=${TB132FU_GOMEMLIMIT:-40GiB}
build_variant=${TB132FU_BUILD_VARIANT:-userdebug}
build_number=${TB132FU_BUILD_NUMBER:-}
preflight_only=${TB132FU_PREFLIGHT_ONLY:-false}
user_build_approved=${TB132FU_USER_BUILD_APPROVED:-false}
installclean_approved=${TB132FU_INSTALLCLEAN_APPROVED:-}
min_free_gib=${TB132FU_MIN_FREE_GIB:-45}
min_swap_gib=${TB132FU_MIN_SWAP_GIB:-32}
targets=("$@")

if [[ ${#targets[@]} -eq 0 ]]; then
    targets=(systemimage systemextimage productimage check-vintf-all)
fi

if ! [[ "$jobs" =~ ^[1-9][0-9]*$ ]]; then
    echo "TB132FU_BUILD_JOBS must be a positive integer, got: $jobs" >&2
    exit 2
fi

case "$build_variant" in
    userdebug|user)
        ;;
    *)
        echo "TB132FU_BUILD_VARIANT must be userdebug or user, got: $build_variant" >&2
        exit 2
        ;;
esac

if [[ -n "$build_number" && ! "$build_number" =~ ^[A-Za-z0-9._-]+$ ]]; then
    echo "TB132FU_BUILD_NUMBER must be one filename-safe word, got: $build_number" >&2
    exit 2
fi

if [[ "$build_variant" == user && -z "$build_number" ]]; then
    echo 'TB132FU_BUILD_NUMBER is required for a user build; refusing an eng.<username> incremental identifier.' >&2
    exit 2
fi

case "$preflight_only" in
    true|false)
        ;;
    *)
        echo "TB132FU_PREFLIGHT_ONLY must be true or false, got: $preflight_only" >&2
        exit 2
        ;;
esac

case "$user_build_approved" in
    true|false)
        ;;
    *)
        echo "TB132FU_USER_BUILD_APPROVED must be true or false, got: $user_build_approved" >&2
        exit 2
        ;;
esac

# The user and userdebug compiler caches are deliberately separate. Refuse a
# mismatched or implicit output selection before lunch or any clean operation.
# Preflight does not build and therefore remains independent of OUT_DIR.
if [[ "$preflight_only" == false || -n "${OUT_DIR:-}" ]]; then
    case "$build_variant" in
        user)
            expected_out_dir=out
            ;;
        userdebug)
            expected_out_dir=out-userdebug
            ;;
    esac
    requested_out_dir=${OUT_DIR:-out}
    if [[ "$requested_out_dir" != "$expected_out_dir" ]]; then
        echo "TB132FU $build_variant build refused: OUT_DIR must be exactly $expected_out_dir, got $requested_out_dir." >&2
        exit 1
    fi
fi

for limit_name in min_free_gib min_swap_gib; do
    limit_value=${!limit_name}
    if ! [[ "$limit_value" =~ ^[1-9][0-9]*$ ]]; then
        echo "$limit_name must be a positive integer, got: $limit_value" >&2
        exit 2
    fi
done

if [[ "$build_variant" == user ]]; then
    out_probe=${OUT_DIR:-out}
    if [[ "$out_probe" != /* ]]; then
        out_probe="$source_root/$out_probe"
    fi
    while [[ ! -e "$out_probe" ]]; do
        parent=$(dirname -- "$out_probe")
        [[ "$parent" != "$out_probe" ]] || break
        out_probe=$parent
    done

    free_bytes=$(df --output=avail -B1 -- "$out_probe" | awk 'NR == 2 { print $1 }')
    required_free_bytes=$((min_free_gib * 1024 * 1024 * 1024))
    if ! [[ "$free_bytes" =~ ^[0-9]+$ ]] || ((free_bytes < required_free_bytes)); then
        echo "User-build preflight requires at least ${min_free_gib} GiB free; found ${free_bytes:-unknown} bytes." >&2
        exit 1
    fi

    swap_kib=$(awk 'NR > 1 { total += $3 } END { print total + 0 }' /proc/swaps)
    # /proc/swaps reports usable pages, which excludes a few KiB of swap-file
    # metadata. Allow up to 1 MiB below the nominal file size while still
    # rejecting a materially undersized or inactive safeguard.
    required_swap_kib=$((min_swap_gib * 1024 * 1024 - 1024))
    if ((swap_kib < required_swap_kib)); then
        echo "User-build preflight requires at least ${min_swap_gib} GiB active swap; found ${swap_kib} KiB." >&2
        exit 1
    fi

    printf 'TB132FU user-build resources: %s bytes free, %s KiB active swap.\n' \
        "$free_bytes" "$swap_kib"
    if [[ "$preflight_only" == false && "$user_build_approved" != true ]]; then
        echo "User build refused: set TB132FU_USER_BUILD_APPROVED=true only after physical acceptance." >&2
        exit 1
    fi
fi

cd -- "$source_root"
export PATH="$local_tools:$PATH"
export WITH_GAPPS="$gapps"
export TB132FU_BUILD_MODE="$mode"
if [[ ! -f "$prebuilt_boot_source" ]]; then
    echo "Missing accepted TB132FU Kernel #${accepted_kernel_number} boot image: $prebuilt_boot_source" >&2
    exit 1
fi
actual_boot_sha256=$(sha256sum "$prebuilt_boot_source" | awk '{print $1}')
if [[ "$actual_boot_sha256" != "$expected_boot_sha256" ]]; then
    echo "Unexpected TB132FU Kernel #${accepted_kernel_number} boot image hash: $actual_boot_sha256" >&2
    exit 1
fi
staged_boot_sha256=
if [[ -f "$prebuilt_boot_staged" ]]; then
    staged_boot_sha256=$(sha256sum "$prebuilt_boot_staged" | awk '{print $1}')
fi
if [[ "$staged_boot_sha256" != "$expected_boot_sha256" ]]; then
    install -D -m 0644 -- "$prebuilt_boot_source" "$prebuilt_boot_staged"
fi
TB132FU_PREBUILT_BOOT_IMAGE=$(realpath --relative-to="$source_root" -- "$prebuilt_boot_staged")
export TB132FU_PREBUILT_BOOT_IMAGE
export SOONG_INCREMENTAL_ANALYSIS=false
export GOMEMLIMIT="$go_limit"
if [[ -n "$build_number" ]]; then
    export BUILD_NUMBER="$build_number"
fi

if [[ "$gapps" == true ]]; then
    systemui_root="$source_root/frameworks/base/packages/SystemUI"
    systemui_config="$systemui_root/res/values/config.xml"
    doze_triggers="$systemui_root/src/com/android/systemui/doze/DozeTriggers.java"
    doze_screen_state="$systemui_root/src/com/android/systemui/doze/DozeScreenState.java"
    doze_parameters="$systemui_root/src/com/android/systemui/statusbar/phone/DozeParameters.java"
    pulsing_gesture_listener="$systemui_root/src/com/android/systemui/shade/PulsingGestureListener.kt"
    falsing_history="$systemui_root/src/com/android/systemui/classifier/HistoryTracker.java"
    falsing_collector="$systemui_root/src/com/android/systemui/classifier/FalsingCollectorImpl.java"
    falsing_manager="$systemui_root/src/com/android/systemui/classifier/BrightLineFalsingManager.java"
    privacy_dot_controller="$systemui_root/src/com/android/systemui/statusbar/events/PrivacyDotViewController.kt"
    home_transition_observer="$source_root/frameworks/base/libs/WindowManager/Shell/src/com/android/wm/shell/transition/HomeTransitionObserver.java"
    home_transition_observer_test="$source_root/frameworks/base/libs/WindowManager/Shell/tests/unittest/src/com/android/wm/shell/transition/HomeTransitionObserverTest.java"
    framework_view="$source_root/frameworks/base/core/java/android/view/View.java"
    framework_view_group="$source_root/frameworks/base/core/java/android/view/ViewGroup.java"
    recents_transition_handler="$source_root/frameworks/base/libs/WindowManager/Shell/src/com/android/wm/shell/recents/RecentsTransitionHandler.java"
    tb132fu_ambient_controller="$source_root/frameworks/base/services/core/java/com/android/server/power/Tb132fuAmbientController.java"
    input_method_manager_service="$source_root/frameworks/base/services/core/java/com/android/server/inputmethod/InputMethodManagerService.java"
    tb132fu_ime_migration="$source_root/frameworks/base/services/core/java/com/android/server/inputmethod/Tb132fuImeMigration.java"
    soong_java_builder="$source_root/build/soong/java/builder.go"
    soong_ninja_runner="$source_root/build/soong/ui/build/ninja.go"
    tb132fu_aod_overlay="$script_dir/overlay/TB132FUSystemUIAodOverlay/res/values/config.xml"
    tb132fu_framework_display_overlay="$script_dir/overlay/TB132FUFrameworkDisplayPowerOverlay/res/values/config.xml"
    tb132fu_device_makefile="$script_dir/device.mk"
    live_wallpaper_feature_source="$source_root/packages/wallpapers/LivePicker/android.software.live_wallpaper.xml"
    tb132fu_gapps_makefile="$script_dir/gapps.mk"
    tb132fu_themepicker_makefile="$script_dir/tb132fu-themepicker.mk"
    tb132fu_pixel_ai_associations="$script_dir/sysconfig/tb132fu-pixel-ai-associations.xml"
    pure_pixel_wallpaper_root="$script_dir/wallpaper/PurePixelWallpaper"
    pure_pixel_wallpaper_blueprint="$pure_pixel_wallpaper_root/Android.bp"
    pure_pixel_wallpaper_manifest="$pure_pixel_wallpaper_root/AndroidManifest.xml"
    pure_pixel_wallpaper_metadata="$pure_pixel_wallpaper_root/res/xml/wallpaper.xml"
    pure_pixel_wallpaper_service="$pure_pixel_wallpaper_root/src/org/purepixel/wallpaper/PurePixelWallpaperService.java"
    pen_service_apk="$script_dir/prebuilt/PenService.apk"
    pen_service_patch_tool="$script_dir/tools/patch_penservice_no_auto_ime.py"
    pen_ime_overlay_root="$script_dir/overlay/TB132FULenovoPenImeDefaultsOverlay"
    pen_ime_overlay_blueprint="$pen_ime_overlay_root/Android.bp"
    pen_ime_overlay_manifest="$pen_ime_overlay_root/AndroidManifest.xml"
    pen_ime_overlay_resources="$pen_ime_overlay_root/res/values/config.xml"
    tb132fu_system_prop="$script_dir/system.prop"
    settings_root="$source_root/packages/apps/Settings"
    settings_display_xml="$settings_root/res/xml/display_settings.xml"
    settings_system_xml="$settings_root/res/xml/system_dashboard_fragment.xml"
    settings_system_desktop_xml="$settings_root/res/xml/system_dashboard_fragment_desktop.xml"
    settings_firmware_xml="$settings_root/res/xml/firmware_version.xml"
    settings_firmware_screen="$settings_root/src/com/android/settings/deviceinfo/firmwareversion/FirmwareVersionScreen.kt"
    settings_aod_screen="$settings_root/src/com/android/settings/display/AmbientDisplayAlwaysOnPreferenceScreen.kt"
    settings_aod_schedule="$settings_root/src/com/android/settings/display/ambient/Tb132fuAodDaytimePreference.kt"
    settings_dt2w="$settings_root/src/com/android/settings/display/TapToWakePreferenceController.java"
    settings_choose_lock="$settings_root/src/com/android/settings/password/ChooseLockGeneric.java"
    settings_setup_lock="$settings_root/src/com/android/settings/password/SetupChooseLockGeneric.java"
    settings_identity="$settings_root/src/com/android/settings/deviceinfo/firmwareversion/PurePixelIdentityPreference.kt"
    settings_security_state="$settings_root/src/com/android/settings/deviceinfo/firmwareversion/PurePixelSecurityState.java"
    settings_security_preference="$settings_root/src/com/android/settings/deviceinfo/firmwareversion/PurePixelSecurityStatePreference.kt"
    updater_installer="$source_root/packages/apps/Updater/app/src/main/java/org/lineageos/updater/controller/UpdateInstaller.java"
    face_service="$source_root/frameworks/base/services/core/java/com/android/server/biometrics/sensors/face/FaceService.java"
    pixel_tablet_props="$source_root/frameworks/base/core/java/com/android/internal/util/PixelTabletAppProps.java"
    integrity_test_props="$source_root/frameworks/base/core/java/com/android/internal/util/Tb132fuIntegrityTestProps.java"
    gms_common_makefile="$source_root/vendor/pixel/gms/common/common-vendor.mk"
    gms_contextual_search="$source_root/vendor/pixel/gms/common/proprietary/product/etc/sysconfig/contextual_search.xml"
    recovery_wipe_data="$source_root/bootable/recovery/install/wipe_data.cpp"
    while IFS=$'\t' read -r contract_path contract_text contract_label; do
        grep -Fq -- "$contract_text" "$contract_path" || {
            echo "TB132FU AOD/falsing source contract lost: $contract_label" >&2
            exit 1
        }
    done <<EOF
$systemui_config	<integer name="doze_enter_display_state_delay">4000</integer>	stock 4000 ms AOD-entry default
$systemui_config	<integer name="falsing_post_aod_wake_grace_period">0</integer>	stock-disabled post-AOD falsing grace
$systemui_config	<bool name="doze_pulsing_uses_touchscreen_double_tap_wake">false</bool>	stock-disabled pulsing touchscreen-DT2W fallback
$systemui_config	<bool name="doze_notification_pulse_ignores_aod_only_suppression">false</bool>	stock-disabled AOD-only notification-pulse exception
$doze_triggers	mPowerManager.isAmbientDisplaySuppressed()	full ambient-suppression fail-closed notification gate
$doze_triggers	shouldSuppressNotificationPulse(true, true,	AOD-only notification-pulse policy linkage
$doze_parameters	return mResources.getInteger(R.integer.doze_enter_display_state_delay);	resource-backed AOD-entry delay
$doze_screen_state	mHandler.postDelayed(mApplyPendingScreenState, enterDozeDelay);	configured AOD-entry delay use
$pulsing_gesture_listener	Settings.Secure.DOUBLE_TAP_TO_WAKE	user-controlled pulsing touchscreen-DT2W setting
$pulsing_gesture_listener	doubleTapEnabled || touchscreenDoubleTapEnabled || singleTapEnabled	pulsing double-tap fallback gate
$falsing_history	if (uptimeMillis < mPostAodWakeGracePeriodEndMs) {	residual wake-event history quarantine
$falsing_collector	mHistoryTracker.startPostAodWakeGracePeriod(gracePeriodMs);	AOD-exit grace trigger
$falsing_manager	|| mHistoryTracker.isWithinPostAodWakeGracePeriod()	post-AOD falsing bypass
$privacy_dot_controller	rotation = currentRotation,	privacy-dot startup rotation state
$home_transition_observer	transitions.registerObserver(this);	persistent Home visibility observation across Launcher restarts
$home_transition_observer	mListener = null;	re-registerable Home observer after Shell interface replacement
$home_transition_observer	mListenerUserId = USER_NULL;	cleared Home-listener user after Shell interface replacement
$home_transition_observer_test	testExternalInterfaceInvalidation_reconnectsTransitionObserver	Shell external-interface replacement regression test
$framework_view	"tb132fu".equalsIgnoreCase(Build.DEVICE);	case-insensitive fitted-device taskbar icon handoff
$framework_view_group	"tb132fu".equalsIgnoreCase(Build.DEVICE);	case-insensitive fitted-device fixed-QSB handoff
$recents_transition_handler	"tb132fu".equalsIgnoreCase(Build.DEVICE);	case-insensitive fitted-device search transition handoff
$pixel_tablet_props	if (!isSupportedDevice(SystemProperties.get("ro.product.device"))	Pixel Tablet UI identity admission on the actual fitted device
$pixel_tablet_props	return DEVICE_TB132FU.equalsIgnoreCase(device);	case-insensitive Pixel Tablet UI identity device selection
$framework_view_group	PIXEL_FLOATING_WIDGET_FOREGROUND_FIELD =	fixed-QSB GhostView field contract
$framework_view_group	"mForegroundOverlayView";	fixed-QSB signed-Launcher GhostView field
$framework_view_group	PIXEL_FLOATING_WIDGET_END_RUNNABLE_FIELD = "mEndRunnable";	fixed-QSB signed-Launcher animation-lifecycle field
$framework_view_group	foreground instanceof GhostView	fixed-QSB real animated-foreground discriminator
$framework_view_group	endRunnable instanceof Runnable	fixed-QSB initialized animation-lifecycle discriminator
$framework_view_group	endRunnableField.get(owner) == null	fixed-QSB finished-animation fail-visible boundary
$tb132fu_ambient_controller	stateRefreshFilter.addAction(Intent.ACTION_SCREEN_OFF);	nighttime AOD screen-off refresh
$tb132fu_ambient_controller	return suppressNow || wasSuppressed != suppressNow;	nighttime AOD suppression reassertion
$input_method_manager_service	maybeMigrateTb132fuLenovoImeLocked(userId);	existing-user LenovoIME migration hook
$tb132fu_ime_migration	static final String MIGRATION_SETTING = "tb132fu_r7_pen_ime_migrated";	one-time LenovoIME migration marker
$tb132fu_ime_migration	return lenovoImeEnabled && !LENOVO_IME_ID.equals(selectedImeId);	preserve explicit LenovoIME selection
$tb132fu_aod_overlay	<integer name="doze_enter_display_state_delay">750</integer>	TB132FU 750 ms AOD-entry delay
$tb132fu_aod_overlay	<integer name="falsing_post_aod_wake_grace_period">1000</integer>	TB132FU 1000 ms post-AOD falsing grace
$tb132fu_aod_overlay	<bool name="doze_pulsing_uses_touchscreen_double_tap_wake">true</bool>	TB132FU notification-pulse touchscreen-DT2W fallback
$tb132fu_aod_overlay	<bool name="doze_notification_pulse_ignores_aod_only_suppression">true</bool>	TB132FU notification pulse through nighttime AOD-only suppression
$recovery_wipe_data	VolumesShareBlockDevice(CACHE_ROOT, METADATA_ROOT)	shared cache/metadata block detection
$recovery_wipe_data	Skipping duplicate /cache erase; it shares the /metadata block device	factory-reset cache-alias deduplication
EOF
    if grep -Eq -- 'TB132FU_FIXED_QSB_(FOREGROUND_HANDOFF_ALPHA|HANDOFF_DELAY_MS|HANDOFF_TIMEOUT_MS)|owner\.getAlpha\(\)|host\.getAlpha\(\)|foreground\.is(AttachedToWindow|Shown)\(\)' \
            "$framework_view_group"; then
        echo 'Fixed QSB handoff again uses an alpha/timing approximation or wrong lifecycle field.' >&2
        exit 1
    fi
    if grep -Fq -- 'c -> transitions.unregisterObserver(this));' \
            "$home_transition_observer"; then
        echo 'Home visibility observer again disconnects with Launcher and can strand the dock.' >&2
        exit 1
    fi
    while IFS=$'\t' read -r contract_path contract_text contract_label; do
        grep -Fq -- "$contract_text" "$contract_path" || {
            echo "TB132FU Settings/setup source contract lost: $contract_label" >&2
            exit 1
        }
    done <<EOF
$settings_display_xml	android:key="tb132fu_refresh_rate"	Display refresh-rate placement
$settings_display_xml	com.android.settings.tb132fu.Tb132fuRefreshRatePreferenceController	Display refresh-rate controller
$settings_system_xml	com.android.settings.tb132fu.Tb132fuPenPreferenceController	System Interaction pen controller
$settings_system_xml	com.android.settings.tb132fu.Tb132fuPogoPreferenceController	System Interaction pogo controller
$settings_system_desktop_xml	com.android.settings.tb132fu.Tb132fuPenPreferenceController	desktop System Interaction pen controller
$settings_system_desktop_xml	com.android.settings.tb132fu.Tb132fuPogoPreferenceController	desktop System Interaction pogo controller
$settings_firmware_xml	android:key="pure_pixel_build"	Android-version Pure Pixel build row
$settings_firmware_xml	android:key="pure_pixel_bootloader_state"	Android-version bootloader-state row
$settings_firmware_xml	android:key="pure_pixel_verified_boot_state"	Android-version Verified Boot row
$settings_firmware_xml	android:key="pure_pixel_verity_mode"	Android-version dm-verity row
$settings_firmware_xml	android:key="pure_pixel_selinux_state"	Android-version SELinux row
$settings_firmware_xml	android:key="pure_pixel_encryption_state"	Android-version encryption row
$settings_firmware_xml	android:key="pure_pixel_widevine_security_level"	Android-version Widevine row
$settings_firmware_screen	PurePixelSecurityState.KEY_WIDEVINE	Catalyst security-state hierarchy
$settings_security_state	SystemProperties.get(PROPERTY_FLASH_LOCKED)	live bootloader lock signal
$settings_security_state	SystemProperties.get(PROPERTY_VERIFIED_BOOT_STATE)	live Verified Boot signal
$settings_security_state	SystemProperties.get(PROPERTY_VERITY_MODE)	live dm-verity signal
$settings_security_state	SELinux.isSELinuxEnabled()	live SELinux availability signal
$settings_security_state	Os.stat(SELINUX_ENFORCE_PATH).st_mode	fixed SELinux enforcement-node identity check
$settings_security_state	classifySelinuxReadFailure(mode, e.errno)	fail-closed SELinux read classification
$settings_security_state	(mode & OsConstants.S_IROTH) != 0	world-readable SELinux node validation
$settings_security_state	errno == OsConstants.EACCES || errno == OsConstants.EPERM	enforcing-policy denial classification
$settings_security_state	KEY_SELINUX.equals(key) ? readSelinuxState() : SelinuxState.UNAVAILABLE	SELinux-only live read scope
$settings_security_state	StorageManager.isFileEncrypted()	live encryption type signal
$settings_security_state	mediaDrm.getPropertyString(WIDEVINE_SECURITY_LEVEL_PROPERTY)	live Widevine plugin level
$settings_security_preference	PurePixelSecurityState.getSummary(context, key)	Catalyst live security summary
$settings_aod_screen	+Tb132fuAodDaytimePreference(context)	native AOD daytime option placement
$settings_aod_schedule	const val KEY = "tb132fu_aod_twilight_schedule"	AOD daytime policy key
$settings_aod_schedule	purpose = R.string.tb132fu_aod_schedule_purpose	Catalyst AOD purpose contract
$settings_dt2w	persist.sys.tb132fu.dt2w	Goodix double-tap-to-wake synchronization
$settings_dt2w	return configSupported || isTb132fu;	TB132FU double-tap-to-wake availability
$tb132fu_device_makefile	tb132fu-pixel-ai-associations.xml	Pixel AI association config installation
$tb132fu_device_makefile	PurePixelWallpaper	Pure Pixel dynamic default wallpaper inclusion
$tb132fu_device_makefile	packages/wallpapers/LivePicker/android.software.live_wallpaper.xml	live-wallpaper feature declaration installation
$live_wallpaper_feature_source	<feature name="android.software.live_wallpaper" />	framework live-wallpaper feature identity
$tb132fu_framework_display_overlay	<string name="default_wallpaper_component" translatable="false">org.purepixel.wallpaper/.PurePixelWallpaperService</string>	Pure Pixel clean-install wallpaper default
$tb132fu_framework_display_overlay	<bool name="config_enableBurnInProtection">false</bool>	no duplicate whole-framebuffer burn-in shifter
$tb132fu_framework_display_overlay	<bool name="config_unplugTurnsOnScreen">true</bool>	visible runtime wired-power feedback
$tb132fu_framework_display_overlay	<bool name="config_cv_available">false</bool>	native Night Light page retained instead of absent Google CV replacement
$tb132fu_framework_display_overlay	<bool name="config_evenDimmerEnabled">false</bool>	native Extra Dim retained instead of unsupported calibrated Even Dimmer path
$tb132fu_framework_display_overlay	<bool name="config_setColorTransformAccelerated">true</bool>	hardware-accelerated native Night Light and Extra Dim
$pure_pixel_wallpaper_blueprint	name: "PurePixelWallpaper"	Pure Pixel wallpaper module identity
$pure_pixel_wallpaper_manifest	package="org.purepixel.wallpaper"	Pure Pixel wallpaper package identity
$pure_pixel_wallpaper_manifest	android:permission="android.permission.BIND_WALLPAPER"	framework-only wallpaper service binding
$pure_pixel_wallpaper_manifest	android:name="android.service.wallpaper"	WallpaperService metadata declaration
$pure_pixel_wallpaper_metadata	android:supportsAmbientMode="false"	AOD wallpaper opt-out
$pure_pixel_wallpaper_metadata	android:supportsMultipleDisplays="true"	external-display wallpaper support
$pure_pixel_wallpaper_service	Configuration.UI_MODE_NIGHT_MASK	light/dark theme selection
$pure_pixel_wallpaper_service	R.drawable.pure_pixel_wallpaper_dark	dark wallpaper artwork selection
$pure_pixel_wallpaper_service	R.drawable.pure_pixel_wallpaper_light	light wallpaper artwork selection
$pure_pixel_wallpaper_service	setOffsetNotificationsEnabled(false)	static wallpaper offset suppression
$tb132fu_pixel_ai_associations	<allow-association target="com.google.android.as.oss" allowed="com.google.android.as" />	Android System Intelligence reciprocal association
$tb132fu_pixel_ai_associations	<allow-association target="com.google.android.as.oss" allowed="com.google.android.inputmethod.latin" />	Gboard reciprocal association
$tb132fu_pixel_ai_associations	<allow-association target="com.google.android.as.oss" allowed="com.google.android.tts" />	Live Caption speech-recognition association
$tb132fu_system_prop	fw.max_users=10	TB132FU switchable-user limit
$tb132fu_system_prop	fw.show_multiuserui=1	TB132FU multiple-users UI enablement
$settings_identity	BidiFormatter.getInstance(isRtl).unicodeWrap(Build.VERSION.INCREMENTAL)	Pure Pixel incremental identity
$updater_installer	power.reboot(PowerManager.REBOOT_RECOVERY_UPDATE);	accurate recovery-OTA reboot reason
$face_service	SensorProperties.STRENGTH_CONVENIENCE	truthful Class 1 Sense face strength
$tb132fu_gapps_makefile	device/lenovo/tb132fu/tb132fu-themepicker.mk	device-owned Theme Picker composition
$tb132fu_themepicker_makefile	include vendor/pixel/themepicker/common/common-vendor.mk	pinned Pixel wallpaper input inclusion
$tb132fu_themepicker_makefile	MagicPortraitSymLink	retained Magic Portrait support
$gms_common_makefile	ModuleMetadataGoogle	Google Play system-update metadata package
$gms_common_makefile	DevicePersonalizationAiAiPrebuiltPixel2025	Android System Intelligence package
$gms_common_makefile	DeviceIntelligenceNetworkPrebuiltAstrea	Android System Intelligence OSS companion
$gms_contextual_search	com.google.android.feature.CONTEXTUAL_SEARCH_LIVE_TRANSLATE	Live Translate feature declaration
EOF
    if grep -Fq -- 'SELinux.isSELinuxEnforced()' "$settings_security_state"; then
        echo 'Settings restored the API that misreports a denied SELinux read as Permissive.' >&2
        exit 1
    fi
    if grep -R -Eq --include='*.te' \
            '^[[:space:]]*allow[[:space:]]+system_app[[:space:]]+selinuxfs([[:space:]]|:)' \
            "$source_root/system/sepolicy" "$script_dir"; then
        echo 'Refusing an SELinux policy relaxation for the Settings status row.' >&2
        exit 1
    fi
    if grep -Fq -- 'pure_pixel_rom' "$settings_firmware_xml" \
            || grep -Fq -- 'PurePixelRomPreference' "$settings_identity"; then
        echo 'TB132FU Settings restored the redundant ROM identity row.' >&2
        exit 1
    fi
    if grep -Fq -- 'power.reboot(PowerManager.REBOOT_RECOVERY);' "$updater_installer"; then
        echo 'Pure Pixel Updater reverted to the misleading factory-reset reboot reason.' >&2
        exit 1
    fi
    if [[ $(grep -Fc -- 'power.reboot(PowerManager.REBOOT_RECOVERY_UPDATE);' \
            "$updater_installer") -ne 1 ]]; then
        echo 'Pure Pixel Updater recovery-update reboot contract is not unique.' >&2
        exit 1
    fi
    if grep -Eq 'postDelayed|new[[:space:]]+Timer|AlarmManager|WAKE_LOCK|INTERNET|ValueAnimator|ObjectAnimator|Thread\.sleep' \
            "$pure_pixel_wallpaper_service" "$pure_pixel_wallpaper_manifest"; then
        echo 'Pure Pixel default wallpaper gained a timer, animation, network, or wake-lock path.' >&2
        exit 1
    fi
    if grep -Fq '<uses-permission' "$pure_pixel_wallpaper_manifest"; then
        echo 'Pure Pixel default wallpaper unexpectedly requests an app permission.' >&2
        exit 1
    fi
    if grep -Eq '"(FINGERPRINT|ID|TYPE|TAGS|SECURITY_PATCH)"[[:space:]]*,' \
            "$pixel_tablet_props"; then
        echo 'Pixel Tablet UI compatibility hook expanded into build or attestation identity.' >&2
        exit 1
    fi
    if grep -Eq 'TB132FU_SETUP_FACE|Tb132fuSetupFace|shouldLaunchBiometricEnrollmentAfterLock' \
            "$settings_choose_lock" "$settings_setup_lock"; then
        echo 'Rejected TB132FU Pixel Setup Face handoff returned to Settings.' >&2
        exit 1
    fi
    if grep -Fq -- 'PACKAGE_PLAY_STORE' "$pixel_tablet_props"; then
        echo 'Rejected Pixel wallpaper Play Store identity returned to the UI compatibility hook.' >&2
        exit 1
    fi
    if [[ -e "$integrity_test_props" ]] ||
            grep -R -Fq -- 'Tb132fuIntegrityTestProps' \
                "$source_root/frameworks/base/core/java" \
                "$source_root/frameworks/base/core/tests"; then
        echo 'Rejected TB132FU TangorPro integrity experiment returned to frameworks/base.' >&2
        exit 1
    fi
    grep -Fqx -- \
        '$(call inherit-product, device/lenovo/tb132fu/tb132fu-themepicker.mk)' \
        "$tb132fu_gapps_makefile" || {
        echo 'TB132FU GApps composition no longer inherits its device-owned Theme Picker policy.' >&2
        exit 1
    }
    grep -Fqx -- \
        'PRODUCT_PACKAGES += PixelLiveWallpaperPrebuilt-26000013' \
        "$tb132fu_themepicker_makefile" || {
        echo 'TB132FU Theme Picker composition lost the guarded Living Universe retest package.' >&2
        exit 1
    }
    if grep -Fq -- 'vendor/pixel/themepicker/products/themepicker.mk' \
            "$tb132fu_gapps_makefile"; then
        echo 'TB132FU GApps composition bypassed the device-owned Theme Picker policy.' >&2
        exit 1
    fi
    if grep -R -Fq -- 'tb132fu_device_settings' \
            "$settings_root/src/com/android/settings" "$settings_root/res/xml"; then
        echo 'TB132FU standalone Pure Pixel settings entry returned; refusing duplicate controls.' >&2
        exit 1
    fi
    while IFS=$'\t' read -r contract_path contract_text contract_label; do
        grep -Fq -- "$contract_text" "$contract_path" || {
            echo "TB132FU Lenovo pen IME source contract lost: $contract_label" >&2
            exit 1
        }
    done <<EOF
$tb132fu_device_makefile	TB132FULenovoPenImeDefaultsOverlay	product overlay inclusion
$pen_ime_overlay_blueprint	name: "TB132FULenovoPenImeDefaultsOverlay"	overlay module identity
$pen_ime_overlay_blueprint	certificate: "platform"	shared PenService signature policy
$pen_ime_overlay_manifest	android:targetPackage="com.lenovo.penservice"	Lenovo PenService overlay target
$pen_ime_overlay_manifest	android:isStatic="true"	boot-time static overlay
$pen_ime_overlay_resources	<bool name="im_is_default">false</bool>	fresh-user IME opt-out
$pen_service_patch_tool	STOCK_APK_SHA256 = "7d43d5a67de8934bd96dfa4119caf145937f78353d25f493fcc812a661f967ef"	qualified stock PenService input
$pen_service_patch_tool	PATCHED_CONTEXT = bytes.fromhex("7110960502000000000000006e10ea060200")	guarded LenovoIME enrollment removal
EOF
    [[ -x "$pen_service_patch_tool" ]] || {
        echo 'TB132FU PenService patch verifier is missing or not executable.' >&2
        exit 1
    }
    observed_pen_service_sha256=$(sha256sum "$pen_service_apk" | awk '{print $1}')
    [[ "$observed_pen_service_sha256" == \
        ea84bb8f625792c9d9d0adc969fb8fda80fcef186d58acfc5832e1b80b3fcc98 ]] || {
        echo 'Lenovo PenService does not match the qualified no-auto-IME derivative.' >&2
        exit 1
    }
    "$pen_service_patch_tool" verify "$pen_service_apk"
    pen_service_resources=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources "$pen_service_apk"
    )
    awk '
        /bool\/im_is_default$/ { found = 1; next }
        found && /\(\) true$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$pen_service_resources" || {
        echo 'Lenovo PenService no longer declares the qualified im_is_default=true resource.' >&2
        exit 1
    }
    if grep -Fq 'ENTER_DOZE_DELAY = 4000' "$doze_screen_state"; then
        echo 'TB132FU AOD/falsing source contract lost: hardcoded 4000 ms doze delay returned.' >&2
        exit 1
    fi
    grep -Fq '" -Djava.io.tmpdir=$$TMPDIR" +' "$soong_java_builder" || {
        echo 'TB132FU build contract lost: JarJar is no longer pinned to Soong TMPDIR.' >&2
        exit 1
    }
    grep -Fq 'cmd.Environment.Set("JAVA_TOOL_OPTIONS", "-Djava.io.tmpdir="+absPath(ctx, config.TempDir()))' \
        "$soong_ninja_runner" || {
        echo 'TB132FU build contract lost: Ninja Java tools are no longer pinned to Soong TMPDIR.' >&2
        exit 1
    }

    aperture_path=${locked_git_paths[aperture]:-}
    expected_aperture_path="$source_relative/packages/apps/Aperture"
    [[ "$aperture_path" == "$expected_aperture_path" ]] || {
        echo "TB132FU source lock must pin Aperture at $expected_aperture_path." >&2
        exit 1
    }
    aperture_blueprint="$project_root/$aperture_path/app/Android.bp"
    [[ -s "$aperture_blueprint" ]] || {
        echo "Missing pinned Aperture Soong definition: $aperture_blueprint" >&2
        exit 1
    }
    grep -Fq 'name: "Aperture"' "$aperture_blueprint" || {
        echo 'Pinned Aperture source does not define the expected Soong module.' >&2
        exit 1
    }
    grep -Fq 'overrides: ["Camera2"]' "$aperture_blueprint" || {
        echo 'Pinned Aperture source does not replace AOSP Camera2.' >&2
        exit 1
    }

    aperture_rotation="$project_root/$aperture_path/app/src/main/java/org/lineageos/aperture/models/Rotation.kt"
    aperture_view_model="$project_root/$aperture_path/app/src/main/java/org/lineageos/aperture/viewmodels/CameraViewModel.kt"
    aperture_leveler="$project_root/$aperture_path/app/src/main/java/org/lineageos/aperture/ui/views/LevelerView.kt"
    grep -Fq 'Math.floorMod(degrees + displayRotation * 90, 360)' "$aperture_rotation" &&
        grep -Fq 'Rotation.fromDegreesInAperture(orientation, displayRotation)' "$aperture_view_model" &&
        grep -Fq 'Rotation.degreesRelativeToDisplay(' "$aperture_leveler" || {
            echo 'Pinned Aperture source lost the display-relative control rotation fix.' >&2
            exit 1
        }

    face_settings="$source_root/packages/apps/Settings/src/com/android/settings/biometrics/face/FaceSettings.java"
    [[ -s "$face_settings" ]] || {
        echo "Missing Face Unlock Settings source: $face_settings" >&2
        exit 1
    }
    grep -Fq 'intent.putExtra(ChooseLockSettingsHelper.EXTRA_KEY_FOR_FACE, true);' \
        "$face_settings" || {
            echo 'Face enrollment no-credential fallback is not marked as a face flow.' >&2
            exit 1
        }
    if grep -Fq 'intent.putExtra(ChooseLockSettingsHelper.EXTRA_KEY_FOR_FINGERPRINT, true);' \
        "$face_settings"; then
        echo 'Face enrollment no-credential fallback incorrectly advertises fingerprint.' >&2
        exit 1
    fi

    for name in "${!locked_git_paths[@]}"; do
        locked_path=${locked_git_paths[$name]}
        path="$project_root/$locked_path"
        if [[ ! -d "$path/.git" && ! -f "$path/.git" ]]; then
            echo "Missing pinned TB132FU checkout: $locked_path" >&2
            exit 1
        fi
        actual=$(git -C "$path" rev-parse HEAD)
        if [[ "$actual" != "${locked_git_revisions[$name]}" ]]; then
            echo "Unexpected $locked_path revision: $actual" >&2
            exit 1
        fi
        if [[ "$name" != pixel-gms ]]; then
            dirty=$(git -C "$path" status --porcelain=v1 --untracked-files=all)
            if [[ -n "$dirty" ]]; then
                echo "Unexpected uncommitted input in $locked_path:" >&2
                echo "$dirty" >&2
                exit 1
            fi
        fi
    done

    platform_patch_path=${locked_git_paths[platform-patches]:-}
    [[ -n "$platform_patch_path" ]] || {
        echo 'TB132FU source lock does not identify the platform-patches repository.' >&2
        exit 1
    }
    platform_projects="$project_root/$platform_patch_path/PROJECTS.tsv"
    [[ -s "$platform_projects" ]] || {
        echo "Missing pinned platform project inventory: $platform_projects" >&2
        exit 1
    }
    while IFS=$'\t' read -r platform_project upstream base topic tree patch extra; do
        [[ "$platform_project" == project ]] && continue
        : "$upstream" "$base" "$patch"
        [[ -n "$platform_project" && -n "$topic" && -n "$tree" && -z "${extra:-}" ]] || {
            echo "Malformed platform project inventory row: $platform_project" >&2
            exit 1
        }
        platform_path="$source_root/$platform_project"
        platform_head=$(git -C "$platform_path" rev-parse HEAD)
        platform_tree=$(git -C "$platform_path" rev-parse 'HEAD^{tree}')
        [[ "$platform_head" == "$topic" ]] || {
            echo "Unexpected platform project revision: $platform_project ($platform_head)" >&2
            exit 1
        }
        [[ "$platform_tree" == "$tree" ]] || {
            echo "Unexpected platform project tree: $platform_project ($platform_tree)" >&2
            exit 1
        }
        platform_dirty=$(git -C "$platform_path" status --porcelain=v1 --untracked-files=all)
        if [[ -n "$platform_dirty" ]]; then
            echo "Unexpected uncommitted platform input in $platform_project:" >&2
            echo "$platform_dirty" >&2
            exit 1
        fi
    done <"$platform_projects"

    unresolved=$(rg -l '^version https://git-lfs.github.com/spec/v1$' \
        vendor/pixel 2>/dev/null || true)
    if [[ -n "$unresolved" ]]; then
        echo "Unresolved Git LFS pointers in vendor/pixel:" >&2
        echo "$unresolved" >&2
        exit 1
    fi

    declare -A allowed_gms_dirty_paths=()
    for name in "${!locked_file_paths[@]}"; do
        locked_path=${locked_file_paths[$name]}
        path="$project_root/$locked_path"
        if [[ ! -f "$path" ]]; then
            echo "Missing pinned TB132FU input: $locked_path" >&2
            exit 1
        fi
        actual=$(sha256sum "$path" | awk '{print $1}')
        if [[ "$actual" != "${locked_file_hashes[$name]}" ]]; then
            echo "Unexpected TB132FU input hash: $locked_path ($actual)" >&2
            exit 1
        fi
        case "$locked_path" in
            "$source_relative"/vendor/pixel/gms/*)
                allowed_gms_dirty_paths[${locked_path#"$source_relative"/vendor/pixel/gms/}]=1
                ;;
        esac
    done

    gms_path="$source_root/vendor/pixel/gms"
    while IFS= read -r status_line; do
        [[ -z "$status_line" ]] && continue
        dirty_path=${status_line:3}
        [[ -n "${allowed_gms_dirty_paths[$dirty_path]:-}" ]] || {
            echo "Unexpected dirty path in vendor/pixel/gms: $dirty_path" >&2
            exit 1
        }
    done < <(git -C "$gms_path" status --porcelain=v1 --untracked-files=all)
fi

if [[ "$preflight_only" == true ]]; then
    echo "TB132FU Android 17 $mode $build_variant preflight passed; no build was started."
    exit 0
fi

out_dir=${OUT_DIR:-out}
stamp="$out_dir/.tb132fu-build-composition"
wanted="TB132FU_BUILD_MODE=$mode WITH_GAPPS=$gapps COMPOSITION=$composition VARIANT=$build_variant"
build_number_stamp="$out_dir/.tb132fu-build-number"
wanted_build_number=${build_number:-local}
installed_tree="$out_dir/target/product/tb132fu"
attempt_stamp="$out_dir/.tb132fu-build-attempt"
current=
if [[ -f "$attempt_stamp" ]]; then
    current=$(<"$attempt_stamp")
elif [[ -f "$stamp" ]]; then
    current=$(<"$stamp")
    # Older stamps included BUILD_NUMBER even though changing an incremental
    # label does not change the installed package graph. Accept and migrate
    # that format without forcing an unnecessary installclean.
    current=${current%% BUILD_NUMBER=*}
fi

# Product composition changes can otherwise leave stale installed prebuilts in
# a shared output tree. installclean preserves compiler intermediates while
# rebuilding partition staging and images from the selected package graph.
composition_cleanup=false
if [[ ( -d "$installed_tree" || -f "$attempt_stamp" ) && "$current" != "$wanted" ]]; then
    if [[ "$installclean_approved" != "$out_dir" ]]; then
        echo "TB132FU installclean refused for $out_dir: set TB132FU_INSTALLCLEAN_APPROVED=$out_dir only after reviewing the exact tree." >&2
        exit 1
    fi
    composition_cleanup=true
fi

record_build_attempt() {
    local pending_stamp
    mkdir -p -- "$out_dir"
    pending_stamp=$(mktemp "$out_dir/.tb132fu-build-attempt.XXXXXXXX")
    printf '%s\n' "$wanted" >"$pending_stamp"
    mv -f -- "$pending_stamp" "$attempt_stamp"
}

# CP4A lunch creates a product directory before Ninja runs. Record the
# admitted composition first, including for retries of interrupted builds.
if [[ "$composition_cleanup" == false ]]; then
    record_build_attempt
fi

# shellcheck disable=SC1091
source build/envsetup.sh >/dev/null
lunch "aosp_tb132fu-cp4a-$build_variant" >/dev/null

if [[ "$composition_cleanup" == true ]]; then
    echo "TB132FU composition changed; running installclean before $mode build."
    m installclean
    record_build_attempt
fi

# BUILD_NUMBER is tracked by Soong for build.prop and partition images, but
# misc_info.txt has no dependency on build_number.txt. Invalidate only that
# generated metadata file when the label changes so signing cannot rebuild
# images with stale AVB fingerprint properties. This preserves all compiler
# intermediates and installed package staging.
if [[ -d "$installed_tree" ]] && {
    [[ ! -f "$build_number_stamp" ]] ||
        [[ $(<"$build_number_stamp") != "$wanted_build_number" ]]
}; then
    echo "TB132FU build number changed; invalidating generated misc_info metadata."
    rm -f -- "$installed_tree/misc_info.txt"
fi

# An output tree that previously installed AOSP Camera2 can retain either two
# dangling app-local JNI symlinks after Aperture's module override removes the
# real product libraries, or only the empty lib/oat directory skeleton after a
# stopped installclean regenerated no Camera2 payload. Migrate only those exact
# known staging shapes; any APK, compiled OAT file, unfamiliar symlink, or extra
# directory fails closed instead of broadening this into a clean.
legacy_camera2_dir="$installed_tree/product/app/Camera2"
if [[ -e "$legacy_camera2_dir" || -L "$legacy_camera2_dir" ]]; then
    [[ -d "$legacy_camera2_dir" && ! -L "$legacy_camera2_dir" ]] || {
        echo 'TB132FU found a non-directory Camera2 staging root; refusing cleanup.' >&2
        exit 1
    }
    legacy_camera2_tinyplanet="$legacy_camera2_dir/lib/arm64/libjni_tinyplanet.so"
    legacy_camera2_jpegutil="$legacy_camera2_dir/lib/arm64/libjni_jpegutil.so"
    legacy_camera2_shape=$(find "$legacy_camera2_dir" -mindepth 1 -maxdepth 4 \
        -printf '%y\t%P\n' | LC_ALL=C sort)
    expected_camera2_empty_shape=$'d\tlib\nd\tlib/arm64\nd\toat\nd\toat/arm64'
    expected_camera2_symlink_shape=$'d\tlib\nd\tlib/arm64\nl\tlib/arm64/libjni_jpegutil.so\nl\tlib/arm64/libjni_tinyplanet.so'
    if [[ "$legacy_camera2_shape" == "$expected_camera2_empty_shape" ]]; then
        rmdir -- "$legacy_camera2_dir/lib/arm64" "$legacy_camera2_dir/lib" \
            "$legacy_camera2_dir/oat/arm64" "$legacy_camera2_dir/oat" \
            "$legacy_camera2_dir"
        echo 'TB132FU removed only the qualified empty Camera2 staging skeleton.'
    elif [[ "$legacy_camera2_shape" == "$expected_camera2_symlink_shape" &&
           $(readlink -- "$legacy_camera2_tinyplanet") == /product/lib64/libjni_tinyplanet.so &&
           $(readlink -- "$legacy_camera2_jpegutil") == /product/lib64/libjni_jpegutil.so ]]; then
        unlink -- "$legacy_camera2_tinyplanet"
        unlink -- "$legacy_camera2_jpegutil"
        rmdir -- "$legacy_camera2_dir/lib/arm64" "$legacy_camera2_dir/lib" \
            "$legacy_camera2_dir"
        echo 'TB132FU removed only the two qualified stale Camera2 JNI symlinks.'
    else
        echo 'TB132FU found unexpected Camera2 staging residue; refusing broad cleanup.' >&2
        find "$legacy_camera2_dir" -mindepth 1 -maxdepth 4 -printf '%y %P -> %l\n' >&2
        exit 1
    fi
fi

m -j"$jobs" "${targets[@]}"

if [[ "$gapps" == true ]]; then
    aperture_apk="$installed_tree/product/app/Aperture/Aperture.apk"
    face_unlock_apk="$installed_tree/system_ext/priv-app/FaceUnlock/FaceUnlock.apk"
    aperture_app_lock="$installed_tree/product/etc/sysconfig/tb132fu-aperture-app-lock-exempt.xml"
    pixel_ai_associations="$installed_tree/product/etc/sysconfig/tb132fu-pixel-ai-associations.xml"
    pen_ime_overlay_apk="$installed_tree/product/overlay/TB132FULenovoPenImeDefaultsOverlay.apk"
    systemui_aod_overlay_apk="$installed_tree/product/overlay/TB132FUSystemUIAodOverlay.apk"
    pen_service_installed_apk="$installed_tree/product/priv-app/LenovoPenService/LenovoPenService.apk"
    systemui_apk="$installed_tree/system_ext/priv-app/SystemUI/SystemUI.apk"
    settings_apk="$installed_tree/system_ext/priv-app/Settings/Settings.apk"
    system_build_prop="$installed_tree/system/build.prop"
    platform_sepolicy_cil="$installed_tree/system/etc/selinux/plat_sepolicy.cil"
    contextual_search_config="$installed_tree/product/etc/sysconfig/contextual_search.xml"
    module_metadata_apk="$installed_tree/product/app/ModuleMetadataGoogle/ModuleMetadataGoogle.apk"
    android_system_intelligence_apk="$installed_tree/product/priv-app/DevicePersonalizationAiAiPrebuiltPixel2025/DevicePersonalizationAiAiPrebuiltPixel2025.apk"
    android_system_intelligence_oss_apk="$installed_tree/product/priv-app/DeviceIntelligenceNetworkPrebuiltAstrea/DeviceIntelligenceNetworkPrebuiltAstrea.apk"
    wallpaper_picker_google_apk="$installed_tree/system_ext/priv-app/WallpaperPickerGoogleRelease/WallpaperPickerGoogleRelease.apk"
    pixel_wallpapers_apk="$installed_tree/product/app/PixelWallpapers2025/PixelWallpapers2025.apk"
    ai_wallpapers_apk="$installed_tree/product/app/WallpaperAIPrebuilt_10000372/WallpaperAIPrebuilt_10000372.apk"
    emoji_wallpapers_apk="$installed_tree/product/app/WallpaperEmojiPrebuilt-foldable-wallpaper/WallpaperEmojiPrebuilt-foldable-wallpaper.apk"
    pixel_live_wallpaper_apk="$installed_tree/product/priv-app/PixelLiveWallpaperPrebuilt-26000013/PixelLiveWallpaperPrebuilt-26000013.apk"
    wallpaper_effect_apk="$installed_tree/product/priv-app/WallpaperEffect/WallpaperEffect.apk"
    magic_portrait_apk="$installed_tree/system_ext/priv-app/MagicPortraitWallpapers/MagicPortraitWallpapers.apk"
    pixel_themes_stub_apk="$installed_tree/product/app/PixelThemesStub2025/PixelThemesStub2025.apk"
    pure_pixel_wallpaper_apk="$installed_tree/product/app/PurePixelWallpaper/PurePixelWallpaper.apk"
    live_wallpaper_feature="$installed_tree/product/etc/permissions/android.software.live_wallpaper.xml"
    framework_display_overlay_apk="$installed_tree/product/overlay/TB132FUFrameworkDisplayPowerOverlay.apk"
    [[ -s "$aperture_apk" ]] || {
        echo 'TB132FU build is missing the source-built Aperture system app.' >&2
        exit 1
    }
    [[ -s "$face_unlock_apk" ]] || {
        echo 'TB132FU Aperture composition lost the required Face Unlock app.' >&2
        exit 1
    }
    [[ -s "$aperture_app_lock" ]] || {
        echo 'TB132FU build is missing the Aperture App Lock exemption.' >&2
        exit 1
    }
    [[ -s "$pixel_ai_associations" ]] || {
        echo 'TB132FU build is missing the Pixel AI reciprocal association config.' >&2
        exit 1
    }
    grep -Fq '<allow-association target="com.google.android.as.oss" allowed="com.google.android.as" />' \
        "$pixel_ai_associations" \
        && grep -Fq '<allow-association target="com.google.android.as.oss" allowed="com.google.android.inputmethod.latin" />' \
            "$pixel_ai_associations" \
        && grep -Fq '<allow-association target="com.google.android.as.oss" allowed="com.google.android.tts" />' \
            "$pixel_ai_associations" || {
        echo 'TB132FU build lost a required ASI OSS client association.' >&2
        exit 1
    }
    [[ -s "$pen_ime_overlay_apk" ]] || {
        echo 'TB132FU build is missing the Lenovo pen IME defaults overlay.' >&2
        exit 1
    }
    for required_payload in "$settings_apk" "$systemui_apk" "$systemui_aod_overlay_apk" \
            "$pen_service_installed_apk" "$system_build_prop" "$platform_sepolicy_cil" \
            "$contextual_search_config" "$module_metadata_apk" \
            "$android_system_intelligence_apk" "$android_system_intelligence_oss_apk" \
            "$wallpaper_picker_google_apk" "$pixel_wallpapers_apk" \
            "$ai_wallpapers_apk" "$emoji_wallpapers_apk" \
            "$pixel_live_wallpaper_apk" "$wallpaper_effect_apk" "$magic_portrait_apk" \
            "$pixel_themes_stub_apk" "$pure_pixel_wallpaper_apk" \
            "$live_wallpaper_feature" \
            "$framework_display_overlay_apk"; do
        [[ -s "$required_payload" ]] || {
            echo "TB132FU build is missing a required Settings/Mainline/translation/wallpaper payload: $required_payload" >&2
            exit 1
        }
    done
    require_apk_package() {
        local apk=$1 expected_package=$2 payload_label=$3 badging
        badging=$("$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump badging "$apk")
        grep -Fq "package: name='$expected_package'" <<<"$badging" || {
            echo "TB132FU build produced an unexpected $payload_label package identity." >&2
            exit 1
        }
    }
    require_apk_package "$android_system_intelligence_oss_apk" \
        com.google.android.as.oss 'ASI OSS companion'
    require_apk_package "$wallpaper_picker_google_apk" \
        com.google.android.apps.wallpaper 'Pixel Wallpaper & style'
    require_apk_package "$pixel_wallpapers_apk" \
        com.google.android.apps.wallpaper.pixel 'Pixel wallpaper catalog'
    require_apk_package "$ai_wallpapers_apk" \
        com.google.android.apps.aiwallpapers 'AI wallpaper'
    require_apk_package "$emoji_wallpapers_apk" \
        com.google.android.apps.emojiwallpaper 'emoji wallpaper'
    require_apk_package "$pixel_live_wallpaper_apk" \
        com.google.pixel.livewallpaper 'Pixel Living Universe delivery'
    require_apk_package "$wallpaper_effect_apk" \
        com.google.android.wallpaper.effects 'wallpaper effects'
    require_apk_package "$magic_portrait_apk" \
        com.google.android.apps.magicportrait 'Magic Portrait wallpaper'
    require_apk_package "$pixel_themes_stub_apk" \
        com.google.android.apps.customization.pixel 'Pixel Themes delivery stub'
    require_apk_package "$pure_pixel_wallpaper_apk" \
        org.purepixel.wallpaper 'Pure Pixel dynamic default wallpaper'
    grep -Fq '<feature name="android.software.live_wallpaper" />' \
        "$live_wallpaper_feature" || {
        echo 'TB132FU build lost the live-wallpaper feature declaration required by the Pixel picker.' >&2
        exit 1
    }
    pure_pixel_wallpaper_manifest_dump=$( \
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump xmltree \
            --file AndroidManifest.xml "$pure_pixel_wallpaper_apk"
    )
    pure_pixel_wallpaper_metadata_dump=$( \
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump xmltree \
            --file res/xml/wallpaper.xml "$pure_pixel_wallpaper_apk"
    )
    pure_pixel_wallpaper_resources=$( \
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources \
            "$pure_pixel_wallpaper_apk"
    )
    for wallpaper_contract in \
            'android:name(0x01010003)=".PurePixelWallpaperService"' \
            'android.permission.BIND_WALLPAPER' \
            'android.service.wallpaper.WallpaperService' \
            'android.service.wallpaper'; do
        grep -Fq -- "$wallpaper_contract" <<<"$pure_pixel_wallpaper_manifest_dump" || {
            echo "Pure Pixel wallpaper manifest lost contract: $wallpaper_contract" >&2
            exit 1
        }
    done
    if ! grep -Eq 'android:supportsMultipleDisplays.*=true' \
            <<<"$pure_pixel_wallpaper_metadata_dump" || \
            ! grep -Eq 'android:supportsAmbientMode.*=false' \
                <<<"$pure_pixel_wallpaper_metadata_dump"; then
        echo 'Pure Pixel wallpaper metadata lost its multi-display or non-AOD contract.' >&2
        exit 1
    fi
    for wallpaper_drawable in pure_pixel_wallpaper_dark pure_pixel_wallpaper_light; do
        grep -Fq "drawable/$wallpaper_drawable" <<<"$pure_pixel_wallpaper_resources" || {
            echo "Pure Pixel wallpaper APK is missing $wallpaper_drawable." >&2
            exit 1
        }
    done
    if grep -Eq 'android.permission.(INTERNET|WAKE_LOCK)' \
            <<<"$pure_pixel_wallpaper_manifest_dump"; then
        echo 'Pure Pixel wallpaper APK unexpectedly requests network or wake-lock access.' >&2
        exit 1
    fi
    framework_display_overlay_resources=$( \
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources \
            "$framework_display_overlay_apk"
    )
    if ! grep -Fq 'string/default_wallpaper_component' \
            <<<"$framework_display_overlay_resources" || \
            ! grep -Fq 'org.purepixel.wallpaper/.PurePixelWallpaperService' \
                <<<"$framework_display_overlay_resources"; then
        echo 'TB132FU framework overlay did not compile the Pure Pixel wallpaper default.' >&2
        exit 1
    fi
    awk '
        /bool\/config_enableBurnInProtection$/ { found = 1; next }
        found && /\(\) false$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$framework_display_overlay_resources" || {
        echo 'TB132FU framework overlay enabled the duplicate whole-display burn-in shifter.' >&2
        exit 1
    }
    awk '
        /bool\/config_unplugTurnsOnScreen$/ { found = 1; next }
        found && /\(\) true$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$framework_display_overlay_resources" || {
        echo 'TB132FU framework overlay lost visible wired-power wake feedback.' >&2
        exit 1
    }
    awk '
        /bool\/config_cv_available$/ { found = 1; next }
        found && /\(\) false$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$framework_display_overlay_resources" || {
        echo 'TB132FU framework overlay restored the unavailable Google CV replacement and blocked native Night Light.' >&2
        exit 1
    }
    awk '
        /bool\/config_evenDimmerEnabled$/ { found = 1; next }
        found && /\(\) false$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$framework_display_overlay_resources" || {
        echo 'TB132FU framework overlay restored unsupported Even Dimmer and disabled native Extra Dim.' >&2
        exit 1
    }
    awk '
        /bool\/config_setColorTransformAccelerated$/ { found = 1; next }
        found && /\(\) true$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$framework_display_overlay_resources" || {
        echo 'TB132FU framework overlay lost hardware-accelerated Night Light and Extra Dim.' >&2
        exit 1
    }
    camera2_residue=$(find "$installed_tree/system" "$installed_tree/system_ext" \
        "$installed_tree/product" \
        \( -path '*/app/Camera2' -o -path '*/app/Camera2/*' \
           -o -path '*/priv-app/Camera2' -o -path '*/priv-app/Camera2/*' \) \
        -print 2>/dev/null || true)
    [[ -z "$camera2_residue" ]] || {
        echo 'TB132FU build retained Camera2 payload residue despite the Aperture replacement:' >&2
        echo "$camera2_residue" >&2
        exit 1
    }
    aperture_badging=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump badging "$aperture_apk"
    )
    grep -Fq "package: name='org.lineageos.aperture'" <<<"$aperture_badging" || {
        echo 'TB132FU build produced an unexpected Aperture package identity.' >&2
        exit 1
    }
    grep -Fq "application-label:'Camera'" <<<"$aperture_badging" || {
        echo 'TB132FU Aperture launcher label is not Camera.' >&2
        exit 1
    }
    pen_ime_overlay_badging=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump badging "$pen_ime_overlay_apk"
    )
    grep -Fq "package: name='com.lenovo.penservice.overlay.tb132fu_ime_defaults'" \
        <<<"$pen_ime_overlay_badging" || {
            echo 'TB132FU Lenovo pen IME overlay has an unexpected package identity.' >&2
            exit 1
        }
    grep -Fq "overlay: targetPackage='com.lenovo.penservice'" \
        <<<"$pen_ime_overlay_badging" || {
            echo 'TB132FU Lenovo pen IME overlay has an unexpected target.' >&2
            exit 1
        }
    pen_ime_overlay_dump=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources "$pen_ime_overlay_apk"
    )
    awk '
        /bool\/im_is_default$/ { found = 1; next }
        found && /\(\) false$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$pen_ime_overlay_dump" || {
        echo 'TB132FU Lenovo pen IME overlay did not compile im_is_default=false.' >&2
        exit 1
    }
    "$pen_service_patch_tool" verify "$pen_service_installed_apk"
    systemui_aod_overlay_dump=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources \
            "$systemui_aod_overlay_apk"
    )
    awk '
        /bool\/doze_pulsing_uses_touchscreen_double_tap_wake$/ { found = 1; next }
        found && /\(\) true$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$systemui_aod_overlay_dump" || {
        echo 'TB132FU SystemUI overlay did not enable pulsing touchscreen DT2W.' >&2
        exit 1
    }
    awk '
        /bool\/doze_notification_pulse_ignores_aod_only_suppression$/ { found = 1; next }
        found && /\(\) true$/ { correct = 1; exit }
        found && /^    resource / { exit }
        END { exit !(found && correct) }
    ' <<<"$systemui_aod_overlay_dump" || {
        echo 'TB132FU SystemUI overlay did not preserve notification pulses through AOD-only suppression.' >&2
        exit 1
    }
    systemui_resources=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources "$systemui_apk"
    )
    systemui_dex_strings=$(unzip -p "$systemui_apk" 'classes*.dex' | strings)
    grep -Fq 'bool/doze_pulsing_uses_touchscreen_double_tap_wake' \
        <<<"$systemui_resources" \
        && grep -Fq 'touchscreenDoubleTapEnabled' <<<"$systemui_dex_strings" \
        && grep -Fq 'double_tap_to_wake' <<<"$systemui_dex_strings" || {
        echo 'TB132FU SystemUI lost the notification-pulse touchscreen DT2W fallback.' >&2
        exit 1
    }
    grep -Fq 'bool/doze_notification_pulse_ignores_aod_only_suppression' \
        <<<"$systemui_resources" \
        && grep -Fq 'isAmbientDisplaySuppressed' <<<"$systemui_dex_strings" || {
        echo 'TB132FU SystemUI lost the AOD-only notification-pulse exception.' >&2
        exit 1
    }

    settings_resources=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump resources "$settings_apk"
    )
    settings_display_tree=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump xmltree \
            --file res/xml/display_settings.xml "$settings_apk"
    )
    settings_system_tree=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump xmltree \
            --file res/xml/system_dashboard_fragment.xml "$settings_apk"
    )
    settings_system_desktop_tree=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump xmltree \
            --file res/xml/system_dashboard_fragment_desktop.xml "$settings_apk"
    )
    settings_firmware_tree=$(
        "$source_root/prebuilts/sdk/tools/linux/bin/aapt2" dump xmltree \
            --file res/xml/firmware_version.xml "$settings_apk"
    )
    settings_dex_strings=$(unzip -p "$settings_apk" 'classes*.dex' | strings)
    require_compiled_settings_contract() {
        local dump=$1 contract_text=$2 contract_label=$3
        grep -Fq -- "$contract_text" <<<"$dump" || {
            echo "TB132FU compiled Settings contract lost: $contract_label" >&2
            exit 1
        }
    }
    require_compiled_settings_contract "$settings_resources" \
        'string/pure_pixel_build_title' 'Pure Pixel build title resource'
    require_compiled_settings_contract "$settings_resources" \
        'string/pure_pixel_widevine_security_level_title' 'Widevine security title resource'
    require_compiled_settings_contract "$settings_resources" \
        'string/tb132fu_aod_schedule_title' 'AOD daytime title resource'
    require_compiled_settings_contract "$settings_resources" \
        'string/tb132fu_aod_schedule_purpose' 'AOD daytime purpose resource'
    require_compiled_settings_contract "$settings_display_tree" \
        'tb132fu_refresh_rate' 'Display refresh-rate row'
    require_compiled_settings_contract "$settings_display_tree" \
        'com.android.settings.tb132fu.Tb132fuRefreshRatePreferenceController' \
        'Display refresh-rate controller'
    require_compiled_settings_contract "$settings_display_tree" \
        'tap_to_wake' 'Display double-tap-to-wake row'
    require_compiled_settings_contract "$settings_system_tree" \
        'com.android.settings.tb132fu.Tb132fuPenPreferenceController' \
        'System Interaction pen controller'
    require_compiled_settings_contract "$settings_system_tree" \
        'com.android.settings.tb132fu.Tb132fuPogoPreferenceController' \
        'System Interaction pogo controller'
    require_compiled_settings_contract "$settings_system_desktop_tree" \
        'com.android.settings.tb132fu.Tb132fuPenPreferenceController' \
        'desktop System Interaction pen controller'
    require_compiled_settings_contract "$settings_system_desktop_tree" \
        'com.android.settings.tb132fu.Tb132fuPogoPreferenceController' \
        'desktop System Interaction pogo controller'
    require_compiled_settings_contract "$settings_firmware_tree" \
        'pure_pixel_build' 'Android-version Pure Pixel build row'
    require_compiled_settings_contract "$settings_firmware_tree" \
        'com.android.settings.deviceinfo.firmwareversion.PurePixelBuildPreferenceController' \
        'Pure Pixel build controller'
    for security_key in \
            pure_pixel_bootloader_state \
            pure_pixel_verified_boot_state \
            pure_pixel_verity_mode \
            pure_pixel_selinux_state \
            pure_pixel_encryption_state \
            pure_pixel_widevine_security_level; do
        require_compiled_settings_contract "$settings_firmware_tree" \
            "$security_key" "Android-version security row $security_key"
    done
    require_compiled_settings_contract "$settings_firmware_tree" \
        'com.android.settings.deviceinfo.firmwareversion.PurePixelSecurityStatePreferenceController' \
        'live security-state controller'
    require_compiled_settings_contract "$settings_dex_strings" \
        'ro.boot.verifiedbootstate' 'live Verified Boot implementation'
    require_compiled_settings_contract "$settings_dex_strings" \
        '/sys/fs/selinux/enforce' 'live SELinux enforcement-node implementation'
    require_compiled_settings_contract "$settings_dex_strings" \
        'edef8ba9-79d6-4ace-a3c8-27dcd51d21ed' 'Widevine DRM query implementation'
    require_compiled_settings_contract "$settings_dex_strings" \
        'Tb132fuAodDaytimePreference' 'native AOD daytime implementation'
    require_compiled_settings_contract "$settings_dex_strings" \
        'tb132fu_aod_twilight_schedule' 'AOD daytime policy key'
    require_compiled_settings_contract "$settings_dex_strings" \
        'persist.sys.tb132fu.dt2w' 'Goodix double-tap-to-wake synchronization'
    if grep -Eq \
            'TB132FU_SETUP_FACE|Tb132fuSetupFace|shouldLaunchBiometricEnrollmentAfterLock' \
            <<<"$settings_dex_strings"; then
        echo 'TB132FU compiled Settings retained the rejected Pixel Setup Face handoff.' >&2
        exit 1
    fi
    if grep -Fq -- 'tb132fu_device_settings' <<<"$settings_system_tree$settings_system_desktop_tree" \
            || grep -Fq -- 'Tb132fuSettingsFragment' <<<"$settings_dex_strings"; then
        echo 'TB132FU compiled Settings retained the removed standalone device-settings page.' >&2
        exit 1
    fi
    if grep -Fq -- 'pure_pixel_rom' <<<"$settings_firmware_tree$settings_dex_strings"; then
        echo 'TB132FU compiled Settings retained the redundant ROM identity row.' >&2
        exit 1
    fi
    if grep -Eq '^\(allow system_app selinuxfs ' "$platform_sepolicy_cil"; then
        echo 'TB132FU compiled policy weakens system_app access to selinuxfs.' >&2
        exit 1
    fi
    grep -Fq 'ro.apex.updatable=true' "$system_build_prop" || {
        echo 'TB132FU build disabled Google Play APEX system updates.' >&2
        exit 1
    }
    grep -Fxq 'persist.adb.watchdog=0' "$system_build_prop" || {
        echo 'TB132FU build allows stale Test Harness Mode to arm the ADB bootloader watchdog.' >&2
        exit 1
    }
    grep -Fxq 'fw.max_users=10' "$system_build_prop" || {
        echo 'TB132FU build lost its switchable-user limit.' >&2
        exit 1
    }
    grep -Fxq 'fw.show_multiuserui=1' "$system_build_prop" || {
        echo 'TB132FU build disabled the standard Multiple users UI.' >&2
        exit 1
    }
    grep -Fq 'com.google.android.feature.CONTEXTUAL_SEARCH_LIVE_TRANSLATE' \
        "$contextual_search_config" || {
        echo 'TB132FU build lost the Live Translate feature declaration.' >&2
        exit 1
    }
fi

printf '%s\n' "$wanted" >"$stamp"
printf '%s\n' "$wanted_build_number" >"$build_number_stamp"
rm -f -- "$attempt_stamp"

echo "TB132FU Android 17 $mode $build_variant build completed with -j$jobs and GOMEMLIMIT=$go_limit."
