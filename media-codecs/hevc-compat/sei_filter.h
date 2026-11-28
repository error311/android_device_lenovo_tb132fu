/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TB132FU_SEI_FILTER_H
#define TB132FU_SEI_FILTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Input starts at the two-byte HEVC NAL header, not an Annex-B/length prefix. */
bool tb132fu_sei_is_isolated_unsupported_t35(const uint8_t *nal, size_t size);

#endif
