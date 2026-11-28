/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fitted_vcodec_contract.h"
#include "tb132fu_vcodec_shim_contract.h"
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include "sha256.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/system_properties.h>
#include <sys/xattr.h>
#include <unistd.h>

#define TARGET "/vendor/lib/libvcodecdrv.so"
#define SOURCE "/system_ext/lib/tb132fu-vcodec/libvcodecdrv.sei-compat.so"
#define SHIM_SOURCE "/system/lib/tb132fu-audio-delegate/libtb132fu_hevc_sei_compat.so"
#define SHIM_ALIAS "/vendor/lost+found/libtb132fu_hevc_sei_compat.so"
#define TAG "TB132FU-VCodec"

static void status(const char *value) {
    /* Optional observation cannot turn a completed mount into a failed one. */
    (void)__system_property_set("sys.tb132fu.vcodec_compat", value);
}

static int hash_fd(int fd, char out[65]) {
    if (lseek(fd, 0, SEEK_SET) < 0) return -errno;
    struct stat st;
    int result = 0;
    if (fstat(fd, &st)) {
        result = -errno;
        goto done;
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & (S_IWGRP | S_IWOTH))) {
        result = -EPERM;
        goto done;
    }
    struct sha256_state hash;
    erofs_sha256_init(&hash);
    unsigned char buffer[32768], digest[32];
    ssize_t bytes;
    while ((bytes = read(fd, buffer, sizeof(buffer))) != 0) {
        if (bytes < 0) {
            if (errno == EINTR) continue;
            result = -errno;
            goto done;
        }
        if (erofs_sha256_process(&hash, buffer, (unsigned long)bytes)) {
            result = -EIO;
            goto done;
        }
    }
    if (erofs_sha256_done(&hash, digest)) {
        result = -EIO;
        goto done;
    }
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(out + i*2, 3, "%02x", digest[i]);
done:
    return result;
}

static int contexts_match(int left, int right) {
    char source[256], target[256];
    ssize_t a = fgetxattr(left, "security.selinux", source, sizeof(source));
    ssize_t b = fgetxattr(right, "security.selinux", target, sizeof(target));
    return a > 0 && a == b && !memcmp(source, target, (size_t)a);
}

static int readonly_file(const char *path) {
    struct statvfs fs;
    return !statvfs(path, &fs) && (fs.f_flag & ST_RDONLY);
}

/* Init copies fixed immutable vendor files to private snapshots, then uses
 * `file <fixed snapshot> r` descriptors. Reuse its documented
 * ANDROID_FILE_ key encoding, then authenticate every descriptor against the
 * fixed snapshot path and root-owned inode. PID1 is the sole publisher and
 * joins this process before reusing any input. No read/open/map/write of vendor files
 * is granted to this process domain.
 */
static int inherited_fd(const char *path) {
    char key[128] = "ANDROID_FILE_";
    size_t n = strlen(key);
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        if (n + 1 >= sizeof(key)) return -ENAMETOOLONG;
        key[n++] = ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                    (*p >= '0' && *p <= '9')) ? (char)*p : '_';
    }
    key[n] = 0;
    const char *value = getenv(key);
    if (!value || !*value) return -ENOENT;
    char *end;
    errno = 0;
    long number = strtol(value, &end, 10);
    if (errno || *end || number < 0 || number > INT_MAX) return -EINVAL;
    int fd = (int)number;
    int descriptor_flags = fcntl(fd, F_GETFD);
    if (descriptor_flags < 0) return -errno;
    if (fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC)) return -errno;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0) return -errno;
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_PATH)) return -EPERM;
    struct stat from_fd, from_path;
    if (fstat(fd, &from_fd) || lstat(path, &from_path)) return -errno;
    if (!S_ISREG(from_fd.st_mode) || !S_ISREG(from_path.st_mode) ||
        from_fd.st_uid != 0 || (from_fd.st_mode & (S_IWGRP | S_IWOTH)) ||
        from_fd.st_dev != from_path.st_dev || from_fd.st_ino != from_path.st_ino)
        return -EPERM;
    return fd;
}

int main(int argc, char **argv) {
    char hash[65];
    int result;
    bool original_view = false;
    struct stat source, alias;
    int fds[4];
    if (getuid() != 0 || argc != 2) return 1;
    bool selecting = !strcmp(argv[1], "--select");
    if (!selecting && strcmp(argv[1], "--verify")) return 1;
    const char *paths[] = {
        selecting ? "/dev/tb132fu-vcodec/target-before" : "/dev/tb132fu-vcodec/target-after",
        "/dev/tb132fu-vcodec/source", "/dev/tb132fu-vcodec/shim", "/dev/tb132fu-vcodec/alias"
    };
    status("checking");
    for (size_t i = 0; i < 4; ++i) {
        fds[i] = inherited_fd(paths[i]);
        if (fds[i] < 0) { result = fds[i]; goto fail; }
        for (size_t j = 0; j < i; ++j)
            if (fds[i] == fds[j]) { result = -EINVAL; goto fail; }
    }
    result = hash_fd(fds[0], hash);
    if (result) goto fail;
    bool already_active = !strcmp(hash, TB132FU_VCODEC_PATCHED_SHA);
    original_view = !strcmp(hash, TB132FU_VCODEC_ORIGINAL_SHA);
    if (!already_active && strcmp(hash, TB132FU_VCODEC_ORIGINAL_SHA)) {
        status("unsupported-vendor");
        __android_log_print(ANDROID_LOG_WARN, TAG, "Unqualified vendor view; no new selection");
        return 2;
    }
    if (!selecting && !already_active) {
        result = -EIO;
        goto fail;
    }
    result = hash_fd(fds[1], hash);
    if (result) goto fail;
    if (strcmp(hash, TB132FU_VCODEC_PATCHED_SHA) ||
        !contexts_match(fds[1], fds[0]) || !readonly_file(SOURCE)) {
        result = -EINVAL;
        goto fail;
    }
    if (fstat(fds[2], &source) || fstat(fds[3], &alias) ||
        !S_ISREG(source.st_mode) || source.st_uid != 0 ||
        !contexts_match(fds[3], fds[0]) || !readonly_file(SHIM_SOURCE) ||
        !readonly_file(SHIM_ALIAS)) {
        result = -ENOENT;
        goto fail;
    }
    char shim_hash[65], alias_hash[65];
    result = hash_fd(fds[2], shim_hash);
    if (!result) result = hash_fd(fds[3], alias_hash);
    if (result) goto fail;
    if (strcmp(shim_hash, TB132FU_VCODEC_SHIM_SHA) || strcmp(shim_hash, alias_hash)) {
        result = -EINVAL;
        goto fail;
    }
    if (selecting) {
        /* Init installs a safe original-target default before this process.
         * Only this fixed, qualified, immutable file may replace that default.
         * A failed publication leaves the original selected. No mount capability
         * or hardware interface is available in this read-only process domain.
         */
        if (__system_property_set("sys.tb132fu.vcodec_source", SOURCE)) {
            result = -EIO;
            goto fail;
        }
        status("selected");
        return 0;
    }
    if (!readonly_file(TARGET)) {
        result = -EROFS;
        goto fail;
    }
    status("active");
    __android_log_print(ANDROID_LOG_INFO, TAG, "Qualified read-only decoder compatibility active");
    return 0;
fail:
    status(original_view ? "original" :
           selecting ? "selection-failed" : "verification-failed");
    __android_log_print(ANDROID_LOG_ERROR, TAG, "Verification error%d; mode%s", result, argv[1]);
    return 1;
}
