/* SPDX-License-Identifier: Apache-2.0 */
#include "sei_filter.h"

struct rbsp_reader {
    const uint8_t *current;
    const uint8_t *end;
    unsigned zeros;
};

static bool read_byte(struct rbsp_reader *reader, uint8_t *value) {
    if (reader->current == reader->end) return false;
    uint8_t byte = *reader->current++;
    if (reader->zeros >= 2) {
        if (byte == 3) {
            if (reader->current == reader->end || *reader->current > 3) return false;
            byte = *reader->current++;
            reader->zeros = 0;
        } else if (byte <= 2) {
            return false;
        }
    }
    reader->zeros = byte == 0 ? reader->zeros + 1 : 0;
    *value = byte;
    return true;
}

static bool read_length(struct rbsp_reader *reader, size_t *length) {
    size_t total = 0;
    uint8_t byte;
    do {
        if (!read_byte(reader, &byte) || SIZE_MAX - total < byte) return false;
        total += byte;
    } while (byte == 255);
    *length = total;
    return true;
}

bool tb132fu_sei_is_isolated_unsupported_t35(const uint8_t *nal, size_t size) {
    /* This proven single-layer case cannot discard a co-resident HDR message.
     * All malformed, mixed-message, canonical HDR10+ and other NALs pass through.
     */
    static const uint8_t family[] = {0xb5, 0x00, 0x3c, 0x00, 0x10, 0x04, 0x01};
    if (!nal || size < 5 || (nal[0] & 0x81) || (nal[1] & 0xf8) || !(nal[1] & 7))
        return false;
    unsigned type = (nal[0] >> 1) & 63;
    if (type != 39 && type != 40) return false;
    /* The fitted caller supplies the remaining access-unit span and finds
     * its next sync only after H265_parseSEI returns. Classify the first NAL
     * alone; the shim still forwards the complete original span unchanged
     * apart from this one payload-type byte in its private scratch copy.
     * Emulation-prevention bytes keep valid payload data from matching sync.
     */
    for (size_t i = 2; i <= size - 3; ++i) {
        if (nal[i] == 0 && nal[i + 1] == 0 &&
            (nal[i + 2] == 1 ||
             (i <= size - 4 && nal[i + 2] == 0 && nal[i + 3] == 1))) {
            size = i;
            break;
        }
    }
    struct rbsp_reader reader = {nal + 2, nal + size, 0};
    uint8_t byte;
    if (!read_byte(&reader, &byte) || byte != 4) return false;
    size_t payload_size;
    if (!read_length(&reader, &payload_size) || payload_size < 16 ||
        payload_size > (size_t)(reader.end - reader.current)) return false;
    for (size_t i = 0; i < payload_size; ++i) {
        if (!read_byte(&reader, &byte)) return false;
        if (i < sizeof(family) && byte != family[i]) return false;
    }
    if (!read_byte(&reader, &byte) || byte != 0x80) return false;
    while (reader.current != reader.end) {
        if (*reader.current++ != 0) return false;
    }
    return true;
}
