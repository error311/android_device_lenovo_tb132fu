#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace archboot {
struct ReleaseImage {
    std::string buildId;
    std::string filename;
    std::string downloadUrl;
    uint64_t compressedBytes = 0;
    std::string compressedSha256;
    uint64_t imageBytes = 0;
    std::string imageSha256;
};

struct ReleaseCatalog {
    std::string latest;
    std::vector<ReleaseImage> images;
};

bool verifyCatalog(const std::string& document, const std::vector<uint8_t>& signature,
                   const std::vector<uint8_t>& publicKeyDer,
                   const std::string& kernelImage, const std::string& rootUuid,
                   uint32_t appVersion, ReleaseCatalog* result, std::string* error);
}  // namespace archboot
