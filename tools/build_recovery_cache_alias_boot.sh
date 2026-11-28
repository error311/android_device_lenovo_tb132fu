#!/usr/bin/env bash

# Build a new TB132FU boot prebuilt that retains the exact qualified K52
# kernel, DTB, header, command line, and AVB layout while deriving only the
# four-byte recovery WipeData cache-alias correction.

set -euo pipefail
umask 027

if [[ $# -ne 1 ]]; then
    printf 'Usage: %s NEW_OUTPUT_DIRECTORY\n' "$0" >&2
    exit 2
fi

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
device_dir=$(cd -- "$script_dir/.." && pwd)
source_root=$(cd -- "$device_dir/../../.." && pwd)
project_root=$(cd -- "$source_root/../.." && pwd)
output=$(realpath -m -- "$1")
kernel_work="$project_root/android-build/native-tb132fu/kernel-work"

case "$output" in
    "$kernel_work"/out-purepixel17-r7-k52-recovery-cache-alias-*)
        ;;
    *)
        echo 'Output must be a new R7 K52 recovery-cache-alias directory under kernel-work.' >&2
        exit 1
        ;;
esac
[[ ! -e "$output" ]] || {
    printf 'Refusing to overwrite existing output: %s\n' "$output" >&2
    exit 1
}

for tool in cmp cpio diff gzip python3 realpath sha256sum stat; do
    command -v "$tool" >/dev/null || {
        printf 'Missing required host tool: %s\n' "$tool" >&2
        exit 1
    }
done

mkbootimg="$source_root/out-userdebug/host/linux-x86/bin/mkbootimg"
unpack_bootimg="$source_root/out-userdebug/host/linux-x86/bin/unpack_bootimg"
avbtool="$source_root/out-userdebug/host/linux-x86/bin/avbtool"
patcher="$script_dir/patch_recovery_cache_alias.py"
for executable in "$mkbootimg" "$unpack_bootimg" "$avbtool" "$patcher"; do
    [[ -x "$executable" ]] || {
        printf 'Missing executable build input: %s\n' "$executable" >&2
        exit 1
    }
done

k52_root="$kernel_work/out-purepixel17-r5-k52-cip-provenance-final-first-stage"
k52_boot="$k52_root/boot.img"
k52_kernel="$k52_root/components/kernel"
k52_ramdisk="$k52_root/components/ramdisk"
k52_dtb="$k52_root/components/dtb"

require_hash() {
    local path=$1 expected=$2 label=$3 actual
    [[ -f "$path" ]] || {
        printf 'Missing %s: %s\n' "$label" "$path" >&2
        exit 1
    }
    actual=$(sha256sum "$path" | awk '{print $1}')
    [[ "$actual" == "$expected" ]] || {
        printf '%s SHA-256 mismatch: expected %s, got %s\n' "$label" "$expected" "$actual" >&2
        exit 1
    }
}

require_hash "$k52_boot" \
    df0fb806f2a545431c4ceb04958f56748a31b2d9521c4adc9a9ffd5b5ab47271 \
    'qualified K52 boot'
require_hash "$k52_kernel" \
    4bbf6d3400fa08a602907fc299b4526faaca19a4c6375486a73abda105dc71f2 \
    'qualified K52 kernel'
require_hash "$k52_ramdisk" \
    db93c8b4d564037750059afe2e40ce22f6c6c158da866550574fcc3119b0cc14 \
    'qualified K52 ramdisk'
require_hash "$k52_dtb" \
    1da572c4d9ce5d30a2b31722104d5565dc0cc6e4865eaed8e286068e9fc397c3 \
    'qualified Lenovo DTB'
[[ $(stat -c %s "$k52_boot") -eq 67108864 ]] || {
    echo 'Qualified K52 boot no longer matches the 64 MiB boot partition.' >&2
    exit 1
}
"$avbtool" verify_image --image "$k52_boot" >/dev/null

mkdir -- "$output"
mkdir -- "$output/components" "$output/k52-repack-repro" \
    "$output/unpacked" "$output/ramdisk-audit"

cp --reflink=auto --preserve=mode,timestamps "$k52_kernel" "$output/components/kernel"
cp --reflink=auto --preserve=mode,timestamps "$k52_dtb" "$output/components/dtb"
"$patcher" patch "$k52_ramdisk" "$output/components/ramdisk"

pack_boot() {
    local ramdisk=$1 destination=$2
    "$mkbootimg" \
        --header_version 2 \
        --os_version 12.0.0 \
        --os_patch_level 2024-12 \
        --kernel "$output/components/kernel" \
        --ramdisk "$ramdisk" \
        --dtb "$output/components/dtb" \
        --pagesize 0x00000800 \
        --base 0x00000000 \
        --kernel_offset 0x40080000 \
        --ramdisk_offset 0x51100000 \
        --second_offset 0x00000000 \
        --tags_offset 0x47c80000 \
        --dtb_offset 0x0000000047c80000 \
        --board '' \
        --cmdline 'bootopt=64S3,32N2,64N2 buildvariant=user' \
        --output "$destination"
    "$avbtool" add_hash_footer \
        --image "$destination" \
        --partition_name boot \
        --partition_size 67108864 \
        --algorithm NONE \
        --salt e713768d9ec93d36e8ea2103b690bd86075dd6eb10bd4d9fc5042391459dc434 \
        --prop 'com.android.build.boot.fingerprint:' \
        --prop 'com.android.build.boot.os_version:12' \
        --prop 'com.android.build.boot.security_patch:2019-06-06'
    "$avbtool" verify_image --image "$destination" >/dev/null
}

# Prove the pack command and footer inputs reproduce K52 byte-for-byte before
# allowing the derived ramdisk into the same layout.
repro_boot="$output/k52-repack-repro/boot.img"
pack_boot "$k52_ramdisk" "$repro_boot"
cmp -s "$k52_boot" "$repro_boot" || {
    echo 'K52 boot repack is not byte-identical; refusing the R7 derivation.' >&2
    exit 1
}

candidate="$output/boot.img"
pack_boot "$output/components/ramdisk" "$candidate"
[[ $(stat -c %s "$candidate") -eq 67108864 ]] || {
    echo 'R7 recovery candidate does not exactly fill the 64 MiB boot partition.' >&2
    exit 1
}

"$unpack_bootimg" --boot_img "$candidate" --out "$output/unpacked" --format=info \
    >"$output/boot-info.txt"
require_hash "$output/unpacked/kernel" \
    4bbf6d3400fa08a602907fc299b4526faaca19a4c6375486a73abda105dc71f2 \
    'repacked K52 kernel'
require_hash "$output/unpacked/dtb" \
    1da572c4d9ce5d30a2b31722104d5565dc0cc6e4865eaed8e286068e9fc397c3 \
    'repacked Lenovo DTB'
"$patcher" verify "$output/unpacked/ramdisk"

sed -E 's/^ramdisk size: .*/ramdisk size: NORMALIZED/' "$k52_root/boot-info.txt" \
    >"$output/k52-boot-info.normalized.txt"
sed -E 's/^ramdisk size: .*/ramdisk size: NORMALIZED/' "$output/boot-info.txt" \
    >"$output/r7-boot-info.normalized.txt"
diff -u "$output/k52-boot-info.normalized.txt" "$output/r7-boot-info.normalized.txt" \
    >"$output/boot-info.normalized.diff" || {
    echo 'R7 candidate changed a boot header field other than ramdisk size.' >&2
    exit 1
}

gzip -dc "$output/unpacked/ramdisk" >"$output/ramdisk-audit/ramdisk.cpio"
(
    cd -- "$output/ramdisk-audit"
    cpio -idm --quiet --no-absolute-filenames system/bin/recovery <ramdisk.cpio
)
require_hash "$output/ramdisk-audit/system/bin/recovery" \
    f23898a6ef284e058eaff2b425fc1afd4bdeeca39135af47bee63a30adac9839 \
    'R7 patched recovery ELF'

gzip -dc "$k52_ramdisk" >"$output/k52-repack-repro/ramdisk.cpio"
(
    cd -- "$output/k52-repack-repro"
    cpio -idm --quiet --no-absolute-filenames system/bin/recovery <ramdisk.cpio
)
original_recovery="$output/k52-repack-repro/system/bin/recovery"
require_hash "$original_recovery" \
    b87c74b3d8d0dac39c9f9f98be95608bd718c76d0bd55edb97084c9882d0498e \
    'qualified Lenovo recovery ELF'
python3 - "$original_recovery" "$output/ramdisk-audit/system/bin/recovery" <<'PY'
from pathlib import Path
import sys

original = Path(sys.argv[1]).read_bytes()
patched = Path(sys.argv[2]).read_bytes()
differences = [index for index, pair in enumerate(zip(original, patched)) if pair[0] != pair[1]]
if len(original) != len(patched) or differences != list(range(0xE4DE4, 0xE4DE8)):
    raise SystemExit(f"unexpected recovery ELF differences: {differences[:16]}")
if original[0xE4218:0xE4370] != patched[0xE4218:0xE4370]:
    raise SystemExit("standalone WipeCache implementation changed")
PY

candidate_sha=$(sha256sum "$candidate" | awk '{print $1}')
(
    cd -- "$output"
    sha256sum boot.img components/kernel components/ramdisk components/dtb \
        ramdisk-audit/system/bin/recovery >SHA256SUMS
)
cat >"$output/QUALIFICATION.txt" <<EOF
qualified_k52_boot_reproduction=PASS
exact_k52_kernel=PASS
exact_lenovo_dtb=PASS
boot_header_only_ramdisk_size_changed=PASS
recovery_cpio_only_four_guarded_bytes_changed=PASS
wipedata_duplicate_cache_erase_skipped=PASS
standalone_wipecache_unchanged=PASS
avb_none_source_footer=PASS
partition_size_67108864=PASS
candidate_sha256=$candidate_sha
EOF

printf 'Qualified TB132FU R7 K52 recovery-cache-alias boot: %s\n' "$candidate"
printf 'SHA-256: %s\n' "$candidate_sha"
