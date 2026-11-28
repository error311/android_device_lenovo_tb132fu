/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "sei_filter.h"
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>

#ifdef __ANDROID__
_Static_assert(sizeof(void *) == 4, "Fitted libvcodecdrv ABI is ARM32 only");
#endif

/* Exact fitted Thumb ELF: SHA256
 * 4b6bc255f5c0435b4d8f1c6b121b80df24f0a4ed2a2536d801606bb70be04692.
 * The fifth argument is real incoming stack data. The two context words are
 * opaque; their layout and the caller's original compressed buffer stay owned
 * by the vendor implementation. No hardware or decoder resource is acquired here.
 */
typedef int (*parse_sei_fn)(void *, uintptr_t, const uint8_t *, uint32_t, void *);
static pthread_once_t resolve_once = PTHREAD_ONCE_INIT;
static parse_sei_fn original_parse;
static void *original_library;
static atomic_bool reported;

static void resolve_original(void) {
    /* An explicit handle finds the vendor definition even when this dependency
     * precedes it in the global relocation group. Keep the code's process-long
     * loader reference; a cached function pointer must never outlive its DSO.
     */
    original_library = dlopen("libvcodecdrv.so", RTLD_NOW | RTLD_NOLOAD);
    if (original_library) {
        void *symbol = dlsym(original_library, "H265_parseSEI");
        memcpy(&original_parse, &symbol, sizeof(original_parse));
    }
}

__attribute__((visibility("default")))
unsigned tb132fu_hevc_sei_compat_abi(void) { return 0x132f0001U; }

__attribute__((visibility("default")))
int H265_parseSEI(void *context, uintptr_t opaque, const uint8_t *nal,
                  uint32_t size, void *diagnostics) {
    pthread_once(&resolve_once, resolve_original);
    if (!original_parse || original_parse == H265_parseSEI) {
        __android_log_print(ANDROID_LOG_ERROR, "TB132FU-SEI", "Original parser unavailable");
        return -1;
    }
    if (!tb132fu_sei_is_isolated_unsupported_t35(nal, size))
        return original_parse(context, opaque, nal, size, diagnostics);
#if SIZE_MAX == UINT32_MAX
    if (size > SIZE_MAX - 64) return -1;
#endif
    uint8_t *scratch = malloc((size_t)size + 64);
    if (!scratch) return -1;
    memcpy(scratch, nal, size);
    memset(scratch + size, 0, 64);
    /* The first payload type is one EBSP byte at offset2. The UUID then starts
     * B5, which cannot match the vendor HDR_UUID starting42. Its type5 path
     * performs the normal reader cleanup without clearing existing HDR state.
     * This exact path and canonical HDR10+ copies do not retain the input pointer.
     */
    scratch[2] = 5;
    if (!atomic_exchange(&reported, true))
        __android_log_print(ANDROID_LOG_INFO, "TB132FU-SEI", "Isolated unsupported T35 record ignored");
    int result = original_parse(context, opaque, scratch, size, diagnostics);
    free(scratch);
    return result;
}
