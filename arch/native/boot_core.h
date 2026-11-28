#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace archboot {
struct Mount {
    std::string uuid;
    std::string path;
    unsigned deviceMajor = 0;
    unsigned deviceMinor = 0;
    std::string mountId{};
};

bool validUuid(const std::string& value);
bool validNonce(const std::string& value);
std::vector<Mount> portableMounts(const std::string& mountinfo);
std::string kernelBuildId(const std::vector<uint8_t>& notes);
bool compatibleExt4(const uint8_t* superblock, size_t bytes, uint64_t fileBytes,
                    const std::string& expectedUuid);
}  // namespace archboot
