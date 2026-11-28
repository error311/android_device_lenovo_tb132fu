/* SPDX-License-Identifier: Apache-2.0 */
/* Offline only: real selected module bytes, recording callback, no syscall or
 * Android entrypoint. The production main is deliberately not linked here.
 */
#define _GNU_SOURCE
#include "radio_cohort.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct recording {
    const int *fds;
    int calls;
    int failure;
};

static long record_insert(int fd, void *argument) {
    struct recording *state = argument;
    int index = state->calls++;
    assert(index >= 0 && index < 7 && fd == state->fds[index]);
    if (index == state->failure) { errno = EIO; return -1; }
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    int fds[7];
    for (size_t i = 0; i < 7; ++i) {
        const char *name = strrchr(tb132fu_radio_modules[i].path, '/');
        assert(name);
        char path[4096];
        assert(snprintf(path, sizeof(path), "%s/%s", argv[1], name + 1) < (int)sizeof(path));
        fds[i] = open(path, O_RDONLY | O_CLOEXEC);
        assert(fds[i] >= 0);
    }
    struct recording state = {fds, 0, -1};
    struct tb132fu_radio_result result = tb132fu_load_radio_cohort(
            tb132fu_radio_modules, fds, 7, record_insert, &state);
    assert(result.exit_code == 0 && result.loaded_prefix == 7 && state.calls == 7);

    struct tb132fu_radio_module wrong[7];
    memcpy(wrong, tb132fu_radio_modules, sizeof(wrong));
    wrong[6].sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
    state.calls = 0;
    result = tb132fu_load_radio_cohort(wrong, fds, 7, record_insert, &state);
    assert(result.exit_code == 91 && result.first_module == 6 &&
           result.first_errno == EBADMSG && result.loaded_prefix == 0 && state.calls == 0);

    for (int failure = 0; failure < 7; ++failure) {
        state.calls = 0; state.failure = failure;
        result = tb132fu_load_radio_cohort(tb132fu_radio_modules, fds, 7,
                                          record_insert, &state);
        assert(result.exit_code == 92 && result.first_module == (size_t)failure &&
               result.first_errno == EIO && result.first_return == -1 &&
               result.loaded_prefix == (size_t)failure && state.calls == failure + 1);
    }
    int invalid[7];
    memcpy(invalid, fds, sizeof(invalid)); invalid[6] = fds[0];
    state.calls = 0; state.failure = -1;
    result = tb132fu_load_radio_cohort(tb132fu_radio_modules, invalid, 7,
                                      record_insert, &state);
    assert(result.exit_code == 91 && result.first_errno == EINVAL && state.calls == 0);
    invalid[6] = -1;
    result = tb132fu_load_radio_cohort(tb132fu_radio_modules, invalid, 7,
                                      record_insert, &state);
    assert(result.exit_code == 91 && result.first_errno == EBADF && state.calls == 0);
    for (int i = 0; i < 7; ++i) close(fds[i]);
    puts("PASS: actual seven hashes; bad seventh makes zero inserts; all seven insert failure positions preserve first error/prefix and stop; duplicate/invalid FD rejected. No kernel calls.");
    return 0;
}
