/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TB132FU_RADIO_LOADER_H
#define TB132FU_RADIO_LOADER_H
#include <stddef.h>
#include <stdint.h>

struct tb132fu_radio_module {
    const char *path;
    const char *sha256;
    uint64_t bytes;
};

struct tb132fu_radio_result {
    int exit_code;
    size_t first_module;
    size_t loaded_prefix;
    int first_errno;
    long first_return;
};

/* The caller owns borrowed read-only descriptors throughout the transaction.
 * No insert is attempted until every descriptor has passed its size/hash check.
 * A failed insert retains the loaded prefix; it never unloads uncertain owners.
 */
typedef long (*tb132fu_insert_module_fn)(int fd, void *context);
struct tb132fu_radio_result tb132fu_load_radio_cohort(
        const struct tb132fu_radio_module *modules, const int *fds, size_t count,
        tb132fu_insert_module_fn insert, void *context);
#endif
