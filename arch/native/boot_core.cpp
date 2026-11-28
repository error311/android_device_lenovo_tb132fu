#include "boot_core.h"

#include <array>
#include <cstdio>
#include <limits>
#include <sstream>

namespace archboot {
namespace {
uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}
bool hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
std::string hexBytes(const uint8_t* data, size_t size) {
    static constexpr char alphabet[] = "0123456789abcdef";
    std::string result;
    for (size_t n = 0; n < size; ++n) {
        result += alphabet[data[n] >> 4];
        result += alphabet[data[n] & 15];
    }
    return result;
}
}  // namespace

bool validUuid(const std::string& value) {
    if (value.size() != 9 || value[4] != '-') return false;
    for (size_t i = 0; i < value.size(); ++i) if (i != 4 && !hex(value[i])) return false;
    return true;
}

bool validNonce(const std::string& value) {
    if (value.size() != 32) return false;
    for (char c : value) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

std::vector<Mount> portableMounts(const std::string& mountinfo) {
    std::vector<Mount> result;
    if (mountinfo.size() > 1024 * 1024) return result;
    std::istringstream lines(mountinfo);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::vector<std::string> fields;
        for (std::string word; words >> word;) fields.push_back(word);
        if (fields.size() < 10 || fields[3] != "/" || fields[0].size() > 20 ||
            fields[0].find_first_not_of("0123456789") != std::string::npos) continue;
        size_t separator = 6;
        while (separator < fields.size() && fields[separator] != "-") ++separator;
        if (separator + 3 >= fields.size() || fields[separator + 1] != "exfat") continue;
        constexpr char prefix[] = "/mnt/media_rw/";
        if (fields[4].rfind(prefix, 0) != 0) continue;
        const std::string uuid = fields[4].substr(sizeof(prefix) - 1);
        if (!validUuid(uuid)) continue;
        unsigned major = 0, minor = 0;
        char extra = 0;
        if (std::sscanf(fields[2].c_str(), "%u:%u%c", &major, &minor, &extra) != 2 || major != 179) continue;
        bool ambiguous = false;
        for (const auto& previous : result) if (previous.uuid == uuid || previous.path == fields[4]) ambiguous = true;
        if (ambiguous) return {};  // Never pick one of overlapping mounts.
        result.push_back(Mount{uuid, fields[4], major, minor, fields[0]});
    }
    return result;
}

std::string kernelBuildId(const std::vector<uint8_t>& notes) {
    if (notes.empty() || notes.size() > 4096) return {};
    std::string result;
    size_t offset = 0;
    while (offset < notes.size()) {
        if (notes.size() - offset < 12) return {};
        const uint32_t name = le32(notes.data() + offset);
        const uint32_t size = le32(notes.data() + offset + 4);
        const uint32_t type = le32(notes.data() + offset + 8);
        offset += 12;
        if (name > notes.size() - offset || name > 128) return {};
        const bool gnu = name == 4 && notes[offset] == 'G' && notes[offset + 1] == 'N' &&
                         notes[offset + 2] == 'U' && notes[offset + 3] == 0;
        const size_t alignedName = (size_t(name) + 3) & ~size_t(3);
        if (alignedName > notes.size() - offset) return {};
        offset += alignedName;
        if (size > notes.size() - offset || size > 128) return {};
        if (gnu && type == 3) {
            if (!result.empty() || size != 20) return {};
            result = hexBytes(notes.data() + offset, size);
        }
        const size_t alignedSize = (size_t(size) + 3) & ~size_t(3);
        if (alignedSize > notes.size() - offset) return {};
        offset += alignedSize;
    }
    return result;
}

bool compatibleExt4(const uint8_t* sb, size_t bytes, uint64_t fileBytes,
                    const std::string& expectedUuid) {
    if (bytes != 1024 || fileBytes < 4 * 1024 * 1024 || fileBytes % 4096 != 0 ||
        sb[56] != 0x53 || sb[57] != 0xef || le32(sb + 24) != 2) return false;
    const std::string digits = hexBytes(sb + 104, 16);
    const std::string uuid = digits.substr(0, 8) + "-" + digits.substr(8, 4) + "-" +
                             digits.substr(12, 4) + "-" + digits.substr(16, 4) + "-" + digits.substr(20);
    if (uuid != expectedUuid) return false;
    uint64_t blocks = le32(sb + 4);
    if (le32(sb + 96) & 0x80) blocks |= uint64_t(le32(sb + 336)) << 32;
    return blocks != 0 && blocks <= fileBytes / 4096;
}
}  // namespace archboot
