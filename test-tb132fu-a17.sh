#!/usr/bin/env bash

set -euo pipefail

usage() {
    cat <<'EOF'
Usage: device/lenovo/tb132fu/test-tb132fu-a17.sh [atest option ...] test [test ...]

Runs Android tests against the TB132FU userdebug product without changing the
build composition that produced the current Pure Pixel development images.

Optional environment overrides:
  TB132FU_TEST_JOBS       Atest build parallelism (default: 6)
  TB132FU_GOMEMLIMIT      Go/Soong memory limit (default: 40GiB)
  TB132FU_BUILD_NUMBER    Incremental identifier (default: PurePixel17.TB132FU.R7-dev01)
  TB132FU_TEST_TMPDIR     Test temporary directory (default: out-userdebug/.tb132fu-tmp)
  WITH_GAPPS              Product composition (default: true)
EOF
}

if [[ $# -eq 0 ]]; then
    usage >&2
    exit 2
fi

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source_root=$(cd -- "$script_dir/../../.." && pwd)
project_root=$(cd -- "$source_root/../.." && pwd)
source_lock=${TB132FU_SOURCE_LOCK:-$project_root/config/tb132fu-source-lock.tsv}
jobs=${TB132FU_TEST_JOBS:-6}
go_limit=${TB132FU_GOMEMLIMIT:-40GiB}
build_number=${TB132FU_BUILD_NUMBER:-PurePixel17.TB132FU.R7-dev01}
build_mode=${TB132FU_BUILD_MODE:-gapps}
with_gapps=${WITH_GAPPS:-true}

if ! [[ "$jobs" =~ ^[1-9][0-9]*$ ]]; then
    echo "TB132FU_TEST_JOBS must be a positive integer, got: $jobs" >&2
    exit 2
fi

if [[ ! "$build_number" =~ ^[A-Za-z0-9._-]+$ ]]; then
    echo "TB132FU_BUILD_NUMBER must be one filename-safe word, got: $build_number" >&2
    exit 2
fi

if [[ "$build_mode" != gapps || "$with_gapps" != true ]]; then
    echo 'TB132FU tests require TB132FU_BUILD_MODE=gapps and WITH_GAPPS=true.' >&2
    exit 2
fi

# Atest can invoke the Android build before it resolves a test. Keep that work
# out of the release-user tree just as strictly as the mandatory build wrapper.
requested_out_dir=${OUT_DIR:-out-userdebug}
if [[ "$requested_out_dir" != out-userdebug ]]; then
    echo "TB132FU userdebug tests require OUT_DIR=out-userdebug, got: $requested_out_dir" >&2
    exit 2
fi
test_tmp=${TB132FU_TEST_TMPDIR:-$source_root/$requested_out_dir/.tb132fu-tmp}
mkdir -p -- "$test_tmp"

[[ -s "$source_lock" ]] || {
    echo "Missing TB132FU source lock: $source_lock" >&2
    exit 1
}
kernel_boot_path=
expected_boot_sha256=
while IFS=$'\t' read -r kind name path expected extra; do
    if [[ "$kind" == artifact && "$name" == kernel-52-r6-qualified-boot ]]; then
        [[ -n "$path" && -n "$expected" && -z "${extra:-}" ]] || {
            echo 'Malformed kernel-52-r6-qualified-boot source-lock row.' >&2
            exit 1
        }
        kernel_boot_path=$project_root/$path
        expected_boot_sha256=$expected
        break
    fi
done <"$source_lock"
[[ -f "$kernel_boot_path" && -n "$expected_boot_sha256" ]] || {
    echo 'The source lock does not resolve the accepted Kernel #52 boot image.' >&2
    exit 1
}
actual_boot_sha256=$(sha256sum "$kernel_boot_path" | awk '{print $1}')
[[ "$actual_boot_sha256" == "$expected_boot_sha256" ]] || {
    echo 'The accepted Kernel #52 boot image failed its source-lock hash.' >&2
    exit 1
}
prebuilt_boot_staged=$script_dir/prebuilt-local/boot-k52.img
if [[ ! -f "$prebuilt_boot_staged" ]] \
        || [[ $(sha256sum "$prebuilt_boot_staged" | awk '{print $1}') \
        != "$expected_boot_sha256" ]]; then
    install -D -m 0644 -- "$kernel_boot_path" "$prebuilt_boot_staged"
fi
prebuilt_boot_relative=$(realpath --relative-to="$source_root" -- "$prebuilt_boot_staged")

cd -- "$source_root"
export TB132FU_BUILD_MODE="$build_mode"
export WITH_GAPPS="$with_gapps"
export TB132FU_PREBUILT_BOOT_IMAGE="$prebuilt_boot_relative"
export OUT_DIR="$requested_out_dir"
export TMPDIR="$test_tmp"
export BUILD_NUMBER="$build_number"
export GOMEMLIMIT="$go_limit"
export SOONG_INCREMENTAL_ANALYSIS=false

# shellcheck disable=SC1091
source build/envsetup.sh >/dev/null
lunch aosp_tb132fu-cp4a-userdebug >/dev/null

atest -j"$jobs" "$@"
