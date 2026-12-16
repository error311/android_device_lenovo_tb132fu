#pragma once

#include "image_filesystem.h"

#include <string>

namespace archboot {
inline constexpr unsigned kSupportRequestVerifyBeforeMaintenanceWrites = 2;
inline constexpr unsigned kSupportRequestPrepareSnapshot = 3;

struct SupportRequest {
    std::string kernelImage;
    std::string manifestSha256;
    // For a prepare-only request this carries the source anchor. Full
    // image digests are checked separately before the first card write.
    std::string originalSha256;
    std::string volume;
    std::string card;
    std::string installedId;
    std::string operation;
    std::string generation;
    unsigned schemaVersion = 1;
};

std::string supportRequestDocument(const SupportRequest& request);

// Separate from the existing Arch V1 request, including its filename and replay
// namespace. The caller admits the physical SD directory and owns its lifetime.
ImageResult readSupportRequest(int directory, const std::string& kernelImage,
                               SupportRequest* request, bool* exists);
ImageResult armSupportRequest(int directory, const SupportRequest& request);
ImageResult retireSupportRequest(int directory, const std::string& kernelImage,
                                 const std::string& operation, bool consumed,
                                 SupportRequest* request);
}  // namespace archboot
