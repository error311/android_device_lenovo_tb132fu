/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "radio_loader.h"
#include "sha256.h"
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int verify_module(int fd, const struct tb132fu_radio_module *module) {
    struct stat st;
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fstat(fd, &st)) return errno;
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_PATH) ||
            !S_ISREG(st.st_mode) || st.st_size < 0 ||
            (uint64_t)st.st_size != module->bytes) return EINVAL;
    struct sha256_state hash;
    erofs_sha256_init(&hash);
    unsigned char buffer[32768], digest[32];
    uint64_t offset = 0;
    while (offset < module->bytes) {
        size_t wanted = sizeof(buffer);
        if (module->bytes - offset < wanted) wanted = (size_t)(module->bytes - offset);
        ssize_t bytes = pread(fd, buffer, wanted, (off_t)offset);
        if (bytes < 0) { if (errno == EINTR) continue; return errno; }
        if (!bytes) return EIO;
        if (erofs_sha256_process(&hash, buffer, (unsigned long)bytes)) return EIO;
        offset += (uint64_t)bytes;
    }
    if (erofs_sha256_done(&hash, digest)) return EIO;
    char encoded[65];
    for (size_t i = 0; i < sizeof(digest); ++i) snprintf(encoded + 2*i, 3, "%02x", digest[i]);
    return strcmp(encoded, module->sha256) ? EBADMSG : 0;
}

struct tb132fu_radio_result tb132fu_load_radio_cohort(
        const struct tb132fu_radio_module *modules, const int *fds, size_t count,
        tb132fu_insert_module_fn insert, void *context) {
    struct tb132fu_radio_result result = {0};
    if (!modules || !fds || count != 7 || !insert) {
        result.exit_code = 91;
        result.first_errno = EINVAL;
        return result;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!modules[i].path || !modules[i].sha256 || strlen(modules[i].sha256) != 64) {
            result.exit_code = 91; result.first_module = i; result.first_errno = EINVAL;
            return result;
        }
        for (size_t j = 0; j < i; ++j) {
            if (fds[i] == fds[j]) {
                result.exit_code = 91; result.first_module = i; result.first_errno = EINVAL;
                return result;
            }
        }
        int error = verify_module(fds[i], &modules[i]);
        if (error) {
            result.exit_code = 91; result.first_module = i; result.first_errno = error;
            return result;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        errno = 0;
        long value = insert(fds[i], context);
        int error = errno;
        if (value) {
            result.exit_code = 92; result.first_module = i;
            result.first_errno = error; result.first_return = value;
            return result;
        }
        result.loaded_prefix++;
    }
    return result;
}
