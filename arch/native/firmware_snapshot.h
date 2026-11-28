#pragma once

#include "image_filesystem.h"
#include <android-base/unique_fd.h>
#include <sys/types.h>

namespace archboot {
struct FirmwareRule {
    std::string basename;
    uint64_t bytes = 0;
    std::string sha256;
};

struct FirmwareCohort {
    std::string id;
    std::vector<FirmwareRule> files;
};

struct FirmwareSnapshot {
    std::string cohort;
    std::vector<android::base::unique_fd> descriptors;
    std::vector<FirmwareInput> files;
};

bool parseFirmwareRules(const std::string& document, std::vector<FirmwareCohort>* cohorts,
                        std::string* error);
bool readFirmwareSnapshot(int directory, const std::vector<FirmwareCohort>& cohorts,
                          FirmwareSnapshot* result, ImageResult* error,
                          uid_t expectedUid = 0, gid_t expectedGid = 0);
}  // namespace archboot
