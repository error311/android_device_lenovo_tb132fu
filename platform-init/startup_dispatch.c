/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "identity.h"
#include "startup_contract.h"
#include <android/log.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <sys/system_properties.h>
#include <time.h>

int main(int argc, char **argv) {
    char alias[PROP_VALUE_MAX];
    if (argc != 2 || !tb132fu_startup_identity("u:r:tb132fu_bootstrap:s0") ||
            __system_property_get("ro.boot.tb132fu_r", alias) <= 0 ||
            strcmp(alias, TB132FU_STARTUP_ALIAS)) return 90;
    if (!strcmp(argv[1], "--camera-offer")) {
        struct timespec now;
        if (clock_gettime(CLOCK_BOOTTIME, &now) || now.tv_sec < 0 || now.tv_nsec < 0 ||
                now.tv_nsec >= 1000000000L || (uint64_t)now.tv_sec >
                (UINT64_MAX - (uint64_t)now.tv_nsec) / 1000000000ULL) return 98;
        uint64_t ns = (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
        char completion[PROP_VALUE_MAX];
        int count = snprintf(completion, sizeof(completion), "%ld %" PRIu64,
                             (long)getpid(), ns);
        if (count <= 0 || count >= (int)sizeof(completion) ||
                __system_property_set("sys.tb132fu.camera_completion", completion)) return 98;
        /* Exiting zero offers the still-held timed lease to PID1's exact reap
         * callback. There is no independent queued start request. */
        return 0;
    }
    static const struct { const char *operation; const char *script; } operations[] = {
        {"camera", "/system_ext/etc/tb132fu-startup/tb132fu_camera_startup.sh"},
        {"power", "/system_ext/etc/tb132fu-startup/tb132fu_normal_power.sh"},
        {"sleep", "/system_ext/etc/tb132fu-startup/tb132fu_normal_sleep.sh"},
        {"sd-fstab", "/system_ext/etc/tb132fu-startup/tb132fu_native_sd_fstab.sh"},
        {"composition", "/system_ext/etc/tb132fu-startup/tb132fu_v164_native.sh"},
    };
    for (size_t i = 0; i < sizeof(operations)/sizeof(operations[0]); ++i) {
        if (strcmp(argv[1], operations[i].operation)) continue;
        if (setenv("PATH", "/system/bin:/system_ext/bin", 1)) return 91;
        __android_log_print(ANDROID_LOG_INFO, "TB132FU-Startup",
                           "operation=%s domain=tb132fu_bootstrap alias=%s", argv[1], alias);
        /* early-fs can precede logd. This bounded observation is optional and
         * cannot turn a healthy startup operation into a failed transaction. */
        int kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (kmsg >= 0) {
            (void)dprintf(kmsg, "TB132FU_STARTUP_DOMAIN operation=%s domain=tb132fu_bootstrap alias=%s\n",
                          argv[1], alias);
            close(kmsg);
        }
        char *const args[] = {"/system/bin/sh", (char *)operations[i].script, NULL};
        execv(args[0], args);
        __android_log_print(ANDROID_LOG_ERROR, "TB132FU-Startup",
                           "operation=%s exec failed errno=%d", argv[1], errno);
        return 91;
    }
    return 90;
}
