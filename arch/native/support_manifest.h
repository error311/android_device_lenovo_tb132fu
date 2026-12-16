#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace archboot {
inline constexpr uint32_t kLegacySupportSources = 48;
inline constexpr uint32_t kMaxSupportSources = 96;
inline constexpr uint32_t kSupportReaderVersion = 5;
inline constexpr std::size_t kMaxSupportDocumentBytes = 2 * 1024 * 1024;

struct SupportFile {
    uint64_t bytes = 0;
    uint32_t mode = 0;
    std::string sha256;
};

struct SupportPackage {
    std::string role;
    std::string name;
    std::string version;
    std::string filename;
    uint64_t bytes = 0;
    std::string sha256;
    std::map<std::string, SupportFile> files;
    std::map<std::string, std::string> links;
};

struct SupportSource {
    std::string imageBuild;
    std::string releaseKernelImage;
    std::string moduleKernelImage;
    std::string kernelElf;
    std::string kernelBtf;
    std::string kernelRelease;
    // Several original image families can carry the same installed package
    // set. Preserve their individual journal indices without cloning the maps.
    std::shared_ptr<const std::vector<SupportPackage>> payloads;

    bool hasPayloads() const { return payloads && payloads->size() == 3; }
};

struct SupportManifest {
    std::string id;
    std::string kernelImage;
    std::string kernelElf;
    std::string kernelBtf;
    std::string kernelRelease;
    std::string rootUuid;
    std::vector<std::string> changes;
    std::vector<SupportSource> sources;
    std::vector<SupportPackage> packages;
    bool allowSnapshot = false;  // Only an explicitly signed schema 3 route.
};

// The exact signed document is checked independently by Android and the
// early-userspace verifier. Caller outputs stay unchanged on any rejection.
bool verifySupportManifest(const std::string& document,
                           const std::vector<uint8_t>& signature,
                           const std::vector<uint8_t>& publicKeyDer,
                           const std::string& kernelImage,
                           const std::string& kernelElf,
                           const std::string& kernelBtf,
                           const std::string& rootUuid,
                           uint32_t appVersion,
                           SupportManifest* result, std::string* error);
}  // namespace archboot
