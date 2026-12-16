#pragma once

#include "process.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace archboot {
struct SupportPackage;
struct ImageFailure {
    const char* operation = nullptr;
    int64_t code = 0;
    int fileIndex = -1;
};

struct ImageResult {
    std::array<ImageFailure, 16> failures{};
    size_t count = 0;
    bool additionalFailures = false;
    void add(const char* operation, int64_t code, int fileIndex = -1) noexcept {
        if (!code) return;
        if (count == failures.size()) { additionalFailures = true; return; }
        failures[count++] = {operation, code, fileIndex};
    }
    bool ok() const noexcept { return count == 0 && !additionalFailures; }
};

struct FirmwareInput {
    std::string basename;
    int descriptor = -1;
    uint64_t bytes = 0;
    std::string sha256;
};

struct FilesystemPrograms {
    std::string resize = "/system/bin/resize2fs";
    std::string check = "/system/bin/e2fsck";
};

struct FilesystemGrowth {
    ImageResult result;
    ChildResult resize;
    ChildResult check;
    bool resizeAttempted = false;
    bool checkAttempted = false;
};

struct ImageDetails {
    uint64_t usedBytes = 0;
    std::string releaseDocument;
    std::string kernelContractDocument;
    std::string installationDocument;  // Empty on a clean, unprovisioned image.
};

// Observation only: progress cannot cancel or approve a namespace transaction.
using HashProgress = void (*)(uint64_t done, uint64_t total, void* context) noexcept;
enum class HashRead { Default, WholeImage };
bool hashRegularFile(int descriptor, uint64_t bytes, std::string* digest,
                     ImageResult* result, const char* operation, int index = -1,
                     HashProgress progress = nullptr, void* progressContext = nullptr,
                     HashRead readMode = HashRead::Default);
ImageResult inspectImageFilesystem(int descriptor, uint64_t bytes, const std::string& uuid);
ImageResult inspectImageDetails(int descriptor, uint64_t bytes, const std::string& uuid,
                                ImageDetails* details);
// Read-only boot admission can inspect an unclean image. Journal replay remains
// the initramfs fsck's job; error-marked filesystems still fail admission.
ImageResult inspectBootImageDetails(int descriptor, uint64_t bytes, const std::string& uuid,
                                    ImageDetails* details);
// Read-only inspection of the actual package-owned payload, not just its label.
// Caller keeps its admitted image descriptor/lease for the complete operation.
// An authenticated predecessor release may have root:root 0775 module
// directories on its signed payload paths. Target checks stay strict.
ImageResult verifyImageSupportFiles(int descriptor, uint64_t bytes, const std::string& uuid,
                                   const std::vector<SupportPackage>& packages,
                                   bool allowJournalRecovery = false,
                                   const std::string& sourceKernelRelease = {});
// Compare offline user and account data in the private original and proposed views.
ImageResult hashImagePreservedFiles(int fd, uint64_t bytes, const std::string& uuid,
                                    std::string* digest);
// Stamp only a fresh checked staging image. Existing identities are never overwritten.
ImageResult stampImageInstallation(int descriptor, uint64_t bytes, const std::string& uuid,
                                   const std::string& document);
// The caller admits a fresh, authenticated, transaction-owned staging inode.
ImageResult populateImageFirmware(int descriptor, uint64_t bytes, const std::string& uuid,
                                  const std::vector<FirmwareInput>& firmware);
FilesystemGrowth growImageFilesystem(int descriptor, uint64_t originalBytes, uint64_t selectedBytes,
                                     const std::string& uuid, const FilesystemPrograms& programs = {});
}  // namespace archboot
