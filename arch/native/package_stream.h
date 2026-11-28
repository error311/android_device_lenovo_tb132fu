#pragma once

#include "catalog.h"
#include "image_filesystem.h"

#include <cstdint>
#include <functional>

namespace archboot {
struct TransferControl {
    std::function<bool()> cancelled;
    std::function<void(uint64_t, uint64_t)> progress;
};

// All descriptors stay owned by the caller. Targets must be new, empty, private
// regular files. A failure leaves its partial output available for exact cleanup.
ImageResult cacheVerifiedPackage(int source, int target, const ReleaseImage& release,
                                const TransferControl& control = {});
// The input is the service's verified cache, never the caller's writable inode.
// Accept exactly one bounded Zstd frame and the signed expanded size/hash.
ImageResult expandVerifiedPackage(int source, int target, const ReleaseImage& release,
                                 const TransferControl& control = {});
}  // namespace archboot
