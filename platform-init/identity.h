/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TB132FU_STARTUP_IDENTITY_H
#define TB132FU_STARTUP_IDENTITY_H
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

/* Query only our own kernel-maintained security context. No policy changes,
 * external command, caller-selected pathname or diagnostic device access.
 */
static bool tb132fu_startup_identity(const char *expected) {
    if (getuid() || geteuid() || getppid() != 1) return false;
    int fd = open("/proc/self/attr/current", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char context[128];
    ssize_t count;
    do { count = read(fd, context, sizeof(context) - 1); } while (count < 0 && errno == EINTR);
    close(fd);
    if (count <= 0) return false;
    while (count && (context[count-1] == '\0' || context[count-1] == '\n')) --count;
    context[count] = '\0';
    return !strcmp(context, expected);
}
#endif
