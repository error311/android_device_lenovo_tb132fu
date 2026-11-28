/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "identity.h"
#include "radio_cohort.h"
#include <android/log.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>

#define TAG "TB132FU-RadioInit"

/* Use init's existing file-option contract, as the fitted decoder verifier
 * does. Authenticate the borrowed read-only FD against the fixed root-owned
 * module inode. The very same FD is hashed and passed to finit_module.
 */
static int inherited_fd(const char *path) {
    char key[256] = "ANDROID_FILE_";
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
    int fd = (int)number, flags = fcntl(fd, F_GETFL);
    if (flags < 0) return -errno;
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_PATH)) return -EPERM;
    int descriptor_flags = fcntl(fd, F_GETFD);
    if (descriptor_flags < 0 || fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC)) return -errno;
    struct stat from_fd, from_path;
    if (fstat(fd, &from_fd) || lstat(path, &from_path)) return -errno;
    if (!S_ISREG(from_fd.st_mode) || !S_ISREG(from_path.st_mode) ||
            from_fd.st_uid != 0 || (from_fd.st_mode & (S_IWGRP | S_IWOTH)) ||
            from_fd.st_dev != from_path.st_dev || from_fd.st_ino != from_path.st_ino)
        return -EPERM;
    return fd;
}

static long insert_module(int fd, void *unused) {
    (void)unused;
    return syscall(__NR_finit_module, fd, "", 0);
}

int main(int argc, char **argv) {
    (void)argv;
    char alias[PROP_VALUE_MAX];
    if (argc != 1 || !tb132fu_startup_identity("u:r:modprobe:s0") ||
            __system_property_get("ro.boot.tb132fu_r", alias) <= 0 ||
            strcmp(alias, TB132FU_STARTUP_ALIAS)) {
        __android_log_print(ANDROID_LOG_ERROR, TAG, "startup identity refused");
        return 90;
    }
    if (__system_property_set("sys.tb132fu.radio_ready", "0")) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "readiness reset unavailable; cohort admission remains authoritative");
    }
    int fds[7];
    size_t opened = 0;
    for (size_t i = 0; i < 7; ++i) {
        int fd = inherited_fd(tb132fu_radio_modules[i].path);
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_ERROR, TAG,
                    "preflight module=%zu errno=%d; zero inserts", i, -fd);
            while (opened) close(fds[--opened]);
            return 91;
        }
        fds[opened++] = fd;
    }
    __android_log_print(ANDROID_LOG_INFO, TAG, "domain=modprobe alias=%s", alias);
    struct tb132fu_radio_result result = tb132fu_load_radio_cohort(
            tb132fu_radio_modules, fds, 7, insert_module, NULL);
    while (opened) close(fds[--opened]);
    if (result.exit_code) {
        __android_log_print(ANDROID_LOG_ERROR, TAG,
                "first module=%zu exit=%d errno=%d return=%ld loaded_prefix=%zu; no later inserts",
                result.first_module, result.exit_code, result.first_errno,
                result.first_return, result.loaded_prefix);
        return result.exit_code;
    }
    /* Init alone applies the optional WLAN mask and emits the final marker.
     * An optional observation failure must not discard a healthy loaded cohort.
     */
    if (__system_property_set("sys.tb132fu.radio_ready", "1")) {
        __android_log_print(ANDROID_LOG_WARN, TAG, "all modules loaded; readiness observation unavailable");
    }
    return 0;
}
