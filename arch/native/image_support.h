#pragma once

#include "image_filesystem.h"

namespace archboot {
// Admission for this preview's one matched kernel/support cohort. This does not
// authenticate a mutable root filesystem or implement a support update.
bool imageSupportMatches(const ImageDetails& details, const std::string& kernelImage,
                         const std::string& kernelBuildId);
}  // namespace archboot
